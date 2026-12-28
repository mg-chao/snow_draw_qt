#include "snow_canvas_runtime_session.h"
#include "snow_draw_qt/snow_canvas_orientation.h"
#include "snow_canvas_runtime_cleanup.h"
#include "snow_draw_qt/snow_canvas_runtime.h"

#include "snow_canvas_changed_viewports.h"
#include "snow_canvas_ffi_handles.h"
#include "snow_canvas_fill_render.h"
#include "snow_canvas_pressure_mask_atlas.h"
#include "snow_canvas_text.h"
#include "snow_canvas_text_layout.h"
#include "snow_canvas_text_render.h"
#include "snow_canvas_type_conversions.h"
#include "snow_canvas_watermark_renderer.h"

#include <cmath>

#include <QCryptographicHash>
#include <QGuiApplication>

#include <condition_variable>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace snow_canvas_runtime {
namespace {

std::uint8_t measureRestoredText(const SnowSceneDisplayItem* item,
                                 SnowTextLayoutSize* measured) noexcept {
    try {
        const auto layout = snow_canvas_text_layout::measureWrappedTextLayout(
            snow_canvas_text::textFromSceneItem(*item), QFont(), *item, item->width);
        *measured = {layout.layout.width(), layout.layout.height(), layout.content.width(),
                     layout.content.height()};
        return 1;
    } catch (...) {
        return 0;
    }
}

SnowTextLayoutMeasurer restoredTextMeasurer() {
    return qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr
               ? &measureRestoredText
               : nullptr;
}

void clearDrawingCachesForCurrentThread() {
    // Export sessions have no canvas clients, and their threads outlive the document.
    snow_canvas_fill_render::resetHatchTextureCacheForCurrentThread();
    snow_canvas_renderer::resetWatermarkRenderCacheForCurrentThread();
    snow_canvas_text_render::clearRenderCacheForCurrentThread();
    snow_canvas_pressure_mask::clearCacheForCurrentThread();
    snow_clear_speech_bubble_geometry_cache_for_current_thread();
}

QByteArray serializedRuntimeBytes(SnowRuntime runtime,
                                  SnowError (*serialize)(SnowRuntime, SnowSerializedBytes*)) {
    if (runtime == nullptr) {
        return {};
    }
    SnowSerializedBytes bytes = nullptr;
    if (serialize(runtime, &bytes) != SNOW_OK) {
        return {};
    }
    const std::unique_ptr<SnowSerializedBytesImpl, decltype(&snow_serialized_bytes_destroy)>
        snapshot(bytes, &snow_serialized_bytes_destroy);
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    if (snow_serialized_bytes_data(snapshot.get(), &data, &size) != SNOW_OK || size == 0 ||
        size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return {};
    }
    return QByteArray(reinterpret_cast<const char*>(data), static_cast<int>(size));
}

bool toEngineRuntimeConfig(const SnowCanvasRuntimeConfig& config, SnowStyleDefaults& styleDefaults,
                           SnowRuntimeConfig& engineConfig) {
    engineConfig = SnowRuntimeConfig{};
    if (!config.styleDefaults.has_value()) {
        return true;
    }
    if (!snow_canvas_types::toEngineStyleDefaults(*config.styleDefaults, styleDefaults)) {
        return false;
    }
    engineConfig.style_defaults = &styleDefaults;
    return true;
}

std::uint64_t drawingToolMask(const QSet<SnowCanvasTool>& tools) {
    std::uint64_t mask = 0;
    for (const SnowCanvasTool tool : tools) {
        mask |= std::uint64_t{1} << static_cast<unsigned>(snow_canvas_types::toEngineTool(tool));
    }
    return mask;
}

bool applyInitialBoundStyles(SnowRuntime runtime, const SnowCanvasRuntimeConfig& config) {
    if (!config.styleDefaults || !config.styleDefaults->bound)
        return true;
    SnowTextAndArrowCreationStyles styles{};
    ScopedChangedViewportList changes;
    return snow_canvas_types::toEngineTextAndArrowCreationStyles(*config.styleDefaults, styles) &&
           snow_runtime_set_text_and_arrow_creation_styles_ex(runtime, &styles,
                                                              changes.outParam()) == SNOW_OK;
}

void applyDrawingPolicy(SnowRuntime runtime, const SnowCanvasRuntimeConfig& config) {
    // Runtime policy is shared by every viewport attached to this document session.
    ScopedChangedViewportList changedViewports;
    static_cast<void>(snow_runtime_set_quick_selection_disabled_tools_ex(
        runtime, drawingToolMask(config.quickSelectionDisabledTools), changedViewports.outParam()));
    ScopedChangedViewportList exclusionChanges;
    static_cast<void>(snow_runtime_set_automatic_selection_excluded_tools_ex(
        runtime, drawingToolMask(config.automaticSelectionExcludedTools),
        exclusionChanges.outParam()));
    ScopedChangedViewportList selectionChanges;
    static_cast<void>(snow_runtime_set_automatically_select_newly_created_elements_ex(
        runtime, config.automaticallySelectNewlyCreatedElements, selectionChanges.outParam()));
    const bool sharedColor = config.sharedCreationColor && config.sharedCreationColor->isValid();
    ScopedChangedViewportList colorChanges;
    static_cast<void>(snow_runtime_set_creation_color_ex(
        runtime, sharedColor,
        sharedColor ? snow_canvas_types::toEngineColor(*config.sharedCreationColor)
                    : SnowColorRgba8{},
        colorChanges.outParam()));
}

ScopedRuntimeHandle createRuntime(const SnowCanvasRuntimeConfig& config) {
    ScopedRuntimeHandle runtime;
    SnowStyleDefaults styleDefaults{};
    SnowRuntimeConfig engineConfig{};
    if (!toEngineRuntimeConfig(config, styleDefaults, engineConfig) ||
        snow_runtime_create_with_config(&engineConfig, runtime.outParam()) != SNOW_OK ||
        !applyInitialBoundStyles(runtime.get(), config)) {
        runtime.reset();
    }
    if (runtime.get() != nullptr) {
        applyDrawingPolicy(runtime.get(), config);
    }
    return runtime;
}

ScopedRuntimeHandle cloneRuntimeFrom(SnowRuntime source, const SnowCanvasRuntimeConfig& config) {
    ScopedRuntimeHandle runtime;
    if (source == nullptr) {
        return runtime;
    }
    SnowStyleDefaults styleDefaults{};
    SnowRuntimeConfig engineConfig{};
    if (!toEngineRuntimeConfig(config, styleDefaults, engineConfig) ||
        snow_runtime_clone_document_session_with_config(source, &engineConfig,
                                                        runtime.outParam()) != SNOW_OK) {
        runtime.reset();
    }
    if (runtime.get() != nullptr) {
        applyDrawingPolicy(runtime.get(), config);
    }
    return runtime;
}

ScopedRuntimeHandle runtimeFromSerializedSession(const QByteArray& payload,
                                                 const SnowCanvasRuntimeConfig& config) {
    ScopedRuntimeHandle runtime;
    SnowStyleDefaults styleDefaults{};
    SnowRuntimeConfig engineConfig{};
    if (payload.isEmpty() || !toEngineRuntimeConfig(config, styleDefaults, engineConfig)) {
        qWarning("Canvas session restoration failed: stage=input_validation bytes=%lld",
                 static_cast<long long>(payload.size()));
        return runtime;
    }
    const auto status =
        snow_runtime_create_from_drawing(reinterpret_cast<const std::uint8_t*>(payload.constData()),
                                         static_cast<std::size_t>(payload.size()), &engineConfig, 0,
                                         restoredTextMeasurer(), runtime.outParam());
    if (status != SNOW_OK) {
        qWarning("Canvas session restoration failed: stage=deserialize status=%d bytes=%lld",
                 static_cast<int>(status), static_cast<long long>(payload.size()));
        runtime.reset();
    }
    if (runtime.get() != nullptr) {
        applyDrawingPolicy(runtime.get(), config);
    }
    return runtime;
}

ScopedRuntimeHandle runtimeFromSerializedHistory(const QByteArray& payload,
                                                 const SnowCanvasRuntimeConfig& config) {
    ScopedRuntimeHandle runtime;
    SnowStyleDefaults styleDefaults{};
    SnowRuntimeConfig engineConfig{};
    if (payload.isEmpty() || !toEngineRuntimeConfig(config, styleDefaults, engineConfig) ||
        snow_runtime_create_from_drawing(reinterpret_cast<const std::uint8_t*>(payload.constData()),
                                         static_cast<std::size_t>(payload.size()), &engineConfig, 1,
                                         restoredTextMeasurer(), runtime.outParam()) != SNOW_OK ||
        !applyInitialBoundStyles(runtime.get(), config)) {
        runtime.reset();
    }
    if (runtime.get() != nullptr) {
        applyDrawingPolicy(runtime.get(), config);
    }
    return runtime;
}

void destroyNow(SnowRuntime runtime) noexcept {
    if (runtime != nullptr) {
        snow_runtime_destroy(runtime);
    }
}

RuntimeLease leaseRuntime(ScopedRuntimeHandle runtime) {
    if (!runtime.get()) {
        return {};
    }
    return RuntimeLease(runtime.release(), [](SnowRuntime retired) noexcept {
        try {
            enqueueRuntimeCleanup([retired]() noexcept { destroyNow(retired); });
        } catch (...) {
            destroyNow(retired);
        }
    });
}

class RuntimeCleanupQueue final {
  public:
    RuntimeCleanupQueue() : m_worker([this] { run(); }) {}

    ~RuntimeCleanupQueue() {
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            m_stopping = true;
        }
        m_pendingChanged.notify_one();
        m_worker.join();
    }

    void enqueue(std::function<void()> cleanup) {
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            m_pending.push_back(std::move(cleanup));
        }
        m_pendingChanged.notify_one();
    }

    void waitUntilIdle() {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_idle.wait(lock, [this] { return m_pending.empty() && !m_running; });
    }

  private:
    void run() noexcept {
        for (;;) {
            std::function<void()> cleanup;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_pendingChanged.wait(lock, [this] { return m_stopping || !m_pending.empty(); });
                if (m_pending.empty()) {
                    return;
                }
                cleanup = std::move(m_pending.front());
                m_pending.pop_front();
                m_running = true;
            }
            cleanup();
            cleanup = {};
            {
                const std::lock_guard<std::mutex> lock(m_mutex);
                m_running = false;
                if (m_pending.empty()) {
                    m_idle.notify_all();
                }
            }
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_pendingChanged;
    std::condition_variable m_idle;
    std::deque<std::function<void()>> m_pending;
    bool m_stopping = false;
    bool m_running = false;
    std::thread m_worker;
};

RuntimeCleanupQueue& runtimeCleanupQueue() {
    static RuntimeCleanupQueue queue;
    return queue;
}

} // namespace

void enqueueRuntimeCleanup(std::function<void()> cleanup) {
    if (cleanup) {
        runtimeCleanupQueue().enqueue(std::move(cleanup));
    }
}

void waitForRuntimeCleanup() {
    runtimeCleanupQueue().waitUntilIdle();
}

RuntimeSession::RuntimeSession() : RuntimeSession(SnowCanvasRuntimeConfig{}) {}

RuntimeSession::RuntimeSession(const SnowCanvasRuntimeConfig& config)
    : m_config(config), m_runtime(leaseRuntime(createRuntime(m_config))),
      m_smartErase([this] { m_clients.smartEraseChanged(); }) {
    // Register process cleanup before any runtime owner can register its static destructor.
    // The worker then drains detached handles after every runtime owner has been destroyed.
    static_cast<void>(runtimeCleanupQueue());
}

RuntimeSession::~RuntimeSession() {
    m_lifetime.reset();
    destroyRuntimeAsync();
}

bool RuntimeSession::isValid() const {
    return m_runtime.get() != nullptr;
}

bool RuntimeSession::reset() {
    if (!replaceRuntime(createRuntime(m_config), {})) {
        return false;
    }
    clearDrawingCachesForCurrentThread();
    return true;
}

bool RuntimeSession::cloneDocumentSessionFrom(const RuntimeSession& source) {
    if (source.m_runtime.get() == nullptr) {
        return false;
    }

    // Cloning copies the engine's cached layouts, even after its last view has detached.
    return replaceRuntime(cloneRuntimeFrom(source.m_runtime.get(), m_config),
                          {source.renderFont(), source.m_fonts.measured});
}

QByteArray RuntimeSession::serializeDocumentSession() const {
    return serializedRuntimeBytes(m_runtime.get(), &snow_runtime_serialize_document_session_bytes);
}

QByteArray RuntimeSession::serializeDocumentSnapshot() const {
    return serializedRuntimeBytes(m_runtime.get(), &snow_runtime_serialize_document_snapshot_bytes);
}

QByteArray RuntimeSession::documentCheckpoint() const {
    return serializedRuntimeBytes(m_runtime.get(), &snow_runtime_document_checkpoint_bytes);
}

QByteArray RuntimeSession::documentFingerprint() const {
    if (m_runtime.get() == nullptr)
        return {};
    const auto revision = snow_runtime_document_revision(m_runtime.get());
    if (m_fingerprint && m_fingerprint->revision == revision)
        return m_fingerprint->digest;

    const auto bytes = documentCheckpoint();
    if (bytes.isEmpty())
        return {};
    m_fingerprint =
        DocumentFingerprint{revision, QCryptographicHash::hash(bytes, QCryptographicHash::Sha256)};
    return m_fingerprint->digest;
}

QByteArray RuntimeSession::serializeSelectedDrawTemplate() const {
    if (m_runtime.get() == nullptr) {
        return {};
    }
    std::size_t size = 0;
    if (snow_runtime_serialize_selected_draw_template(m_runtime.get(), nullptr, 0, &size) !=
            SNOW_OK ||
        size == 0 || size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return {};
    }
    QByteArray payload(static_cast<int>(size), Qt::Uninitialized);
    std::size_t written = 0;
    if (snow_runtime_serialize_selected_draw_template(
            m_runtime.get(), reinterpret_cast<std::uint8_t*>(payload.data()), size, &written) !=
            SNOW_OK ||
        written != size) {
        return {};
    }
    return payload;
}

bool RuntimeSession::restoreDocumentSession(const QByteArray& payload) {
    return replaceRuntime(runtimeFromSerializedSession(payload, m_config), {});
}

bool RuntimeSession::restoreRenderSnapshot(const SnowCanvasRenderSnapshot& snapshot) {
    return replaceRuntime(runtimeFromSerializedSession(snapshot.document, m_config),
                          {snapshot.baseFont, std::nullopt});
}

QFont RuntimeSession::renderFont() const {
    const auto canvas = m_clients.primaryCanvas();
    auto font = canvas ? canvas->font : m_fonts.snapshot.value_or(QFont());
    // QPainter resolves inherited properties against its paint device. Preserve
    // the actual values even on another widget or after an application font change.
    font.setResolveMask(QFont::AllPropertiesResolved);
    return font;
}

void RuntimeSession::fontEnvironmentChanged(Client& source) {
    // Qt delivers application font and font database changes to each widget.
    // Only the primary canvas can change the shared metrics. Other views may
    // still need to rebuild device-specific caches after a screen change.
    const auto canvas = m_clients.primaryCanvas();
    if (canvas && canvas->client == &source)
        refreshTextMetrics();
    else
        source.refreshTextMetrics();
}

void RuntimeSession::refreshTextMetrics() {
    m_arrowLayouts.clear();
    m_fonts.measured.reset();
    m_clients.refreshTextMetrics();
}

snow_canvas_commands::MutationResult
RuntimeSession::measureArrowText(SnowRuntime runtime, RenderFonts& fonts, const QFont& font) {
    if (fonts.measured != font) {
        if (snow_runtime_invalidate_arrow_text_layouts(runtime) != SNOW_OK)
            return {};
        fonts.measured = font;
    }
    return snow_canvas_text_measurement::measurePendingArrowText(runtime, font, m_arrowLayouts);
}

bool RuntimeSession::prepareArrowText() {
    if (!handle())
        return false;
    const auto result = measureArrowText(handle(), m_fonts, renderFont());
    if (!result.success)
        return false;
    // A presentation scope collects these changes itself. Outside a scope an
    // export or font change may also have affected existing views.
    if (result.changedViewports.get()) {
        const std::weak_ptr<const int> lifetime = m_lifetime;
        const auto runtime = retainHandle();
        m_clients.syncChangedViewports(
            snow_canvas_changed_viewports::idsFromList(result.changedViewports.get()));
        return !lifetime.expired() && runtime == m_runtime;
    }
    return true;
}

QByteArray RuntimeSession::serializeDocumentHistory() const {
    return serializedRuntimeBytes(m_runtime.get(), &snow_runtime_serialize_document_history_bytes);
}

bool RuntimeSession::restoreDocumentHistory(const QByteArray& payload) {
    return replaceRuntime(runtimeFromSerializedHistory(payload, m_config), {});
}

bool RuntimeSession::restoreDocumentHistoryPreservingEditorStyles(const QByteArray& payload) {
    if (m_runtime.get() == nullptr || payload.isEmpty()) {
        return false;
    }
    const auto runtime = retainHandle();
    const std::weak_ptr<const int> lifetime = m_lifetime;
    ScopedPresentationUpdate update(runtime.get());
    if (!update.isActive())
        return false;
    ScopedChangedViewportList changedViewports;
    if (snow_runtime_replace_history_with_text_layouts(
            m_runtime.get(), reinterpret_cast<const std::uint8_t*>(payload.constData()),
            static_cast<std::size_t>(payload.size()), restoredTextMeasurer(),
            changedViewports.outParam()) != SNOW_OK) {
        return false;
    }
    m_fingerprint.reset();
    m_fonts = {};
    m_arrowLayouts.clear();
    const auto canvas = m_clients.primaryCanvas();
    const bool measured = !canvas || measureArrowText(handle(), m_fonts, canvas->font).success;
    if (!update.finish(changedViewports) || !measured)
        return false;
    m_smartErase.reset();
    if (lifetime.expired() || runtime != m_runtime)
        return false;
    syncChangedViewports(changedViewports.get(), TextLayoutState::Measured);
    return true;
}

bool RuntimeSession::clearDocumentPreservingViewports() {
    const std::weak_ptr<const int> lifetime = m_lifetime;
    const auto runtime = retainHandle();
    if (!runtime || !m_clients.prepareForEditingReset() || lifetime.expired() ||
        runtime != m_runtime)
        return false;

    ScopedChangedViewportList changedViewports;
    if (snow_runtime_clear_document_preserving_viewports(runtime.get(),
                                                         changedViewports.outParam()) != SNOW_OK) {
        return false;
    }

    m_fingerprint.reset();
    m_fonts = {};
    m_arrowLayouts.clear();
    m_smartErase.reset();
    if (lifetime.expired()) {
        return false;
    }
    m_clients.resetDocumentRetainedState();
    if (lifetime.expired()) {
        return false;
    }
    syncChangedViewports(changedViewports.get());
    clearDrawingCachesForCurrentThread();
    return true;
}

bool RuntimeSession::prepareForImageExport() {
    const auto engine = retainHandle();
    const std::weak_ptr<const int> lifetime = m_lifetime;
    return engine && m_clients.prepareForImageExport() && !lifetime.expired() &&
           engine == m_runtime;
}

void RuntimeSession::clearRenderState(SnowCanvasRenderCacheScope scope) {
    m_arrowLayouts.clear();
    m_smartErase.clearCache();
    m_clients.clearRenderState();
    if (scope == SnowCanvasRenderCacheScope::RuntimeAndThread)
        clearDrawingCachesForCurrentThread();
}

bool RuntimeSession::setTextAndArrowCreationStyles(const SnowCanvasStyleDefaults& defaults) {
    SnowTextAndArrowCreationStyles styles{};
    ScopedChangedViewportList changes;
    if (!m_runtime || !snow_canvas_types::toEngineTextAndArrowCreationStyles(defaults, styles) ||
        snow_runtime_set_text_and_arrow_creation_styles_ex(m_runtime.get(), &styles,
                                                           changes.outParam()) != SNOW_OK)
        return false;
    m_creationPreferences = styles;
    syncChangedViewports(changes.get());
    return true;
}

bool RuntimeSession::setSharedCreationColor(const std::optional<QColor>& color) {
    if (m_runtime.get() == nullptr || (color && !color->isValid()))
        return false;
    ScopedChangedViewportList changes;
    if (snow_runtime_set_creation_color_ex(m_runtime.get(), color.has_value(),
                                           color ? snow_canvas_types::toEngineColor(*color)
                                                 : SnowColorRgba8{},
                                           changes.outParam()) != SNOW_OK)
        return false;
    m_config.sharedCreationColor = color;
    syncChangedViewports(changes.get());
    return true;
}

bool RuntimeSession::setAutomaticallySelectNewlyCreatedElements(bool enabled) {
    if (m_runtime.get() == nullptr) {
        return false;
    }
    ScopedChangedViewportList changedViewports;
    if (snow_runtime_set_automatically_select_newly_created_elements_ex(
            m_runtime.get(), enabled, changedViewports.outParam()) != SNOW_OK) {
        return false;
    }
    m_config.automaticallySelectNewlyCreatedElements = enabled;
    syncChangedViewports(changedViewports.get());
    return true;
}

bool RuntimeSession::setAutomaticSelectionExcludedTools(const QSet<SnowCanvasTool>& tools) {
    if (m_runtime.get() == nullptr) {
        return false;
    }

    SnowCanvasRuntimeConfig nextConfig = m_config;
    nextConfig.automaticSelectionExcludedTools = tools;
    ScopedChangedViewportList changedViewports;
    if (snow_runtime_set_automatic_selection_excluded_tools_ex(
            m_runtime.get(), drawingToolMask(nextConfig.automaticSelectionExcludedTools),
            changedViewports.outParam()) != SNOW_OK) {
        return false;
    }
    m_config = std::move(nextConfig);
    syncChangedViewports(changedViewports.get());
    return true;
}

bool RuntimeSession::setQuickSelectionDisabledTools(const QSet<SnowCanvasTool>& tools) {
    if (m_runtime.get() == nullptr) {
        return false;
    }

    SnowCanvasRuntimeConfig nextConfig = m_config;
    nextConfig.quickSelectionDisabledTools = tools;
    ScopedChangedViewportList changedViewports;
    if (snow_runtime_set_quick_selection_disabled_tools_ex(
            m_runtime.get(), drawingToolMask(nextConfig.quickSelectionDisabledTools),
            changedViewports.outParam()) != SNOW_OK) {
        return false;
    }
    m_config = std::move(nextConfig);
    syncChangedViewports(changedViewports.get());
    return true;
}

void RuntimeSession::destroyAsync(SnowCanvasRuntime& owner) {
    const std::weak_ptr<const int> lifetime = m_lifetime;
    // A replacement observer may retire the owner instead. That replacement must not
    // resume after detachment and publish a fresh engine into this retired session.
    ++m_replacementGeneration;
    m_clients.detachAndReleaseClients(owner);
    if (lifetime.expired()) {
        return;
    }
    destroyRuntimeAsync();
}

void RuntimeSession::destroyForOwnerDestruction(SnowCanvasRuntime& owner,
                                                OwnerDestructionPolicy policy) {
    if (policy == OwnerDestructionPolicy::DetachClients) {
        m_clients.detachAndReleaseClients(owner);
        return;
    }

    m_clients.abandonClientsWithoutDetach();
    destroyRuntimeAsync();
}

SnowRuntime RuntimeSession::handle() const {
    return m_runtime.get();
}

void RuntimeSession::registerClient(Client* client) {
    const bool firstCanvas = client && client->canvasFont() && !m_clients.primaryCanvas();
    m_clients.registerClient(client);
    if (firstCanvas && handle())
        prepareArrowText();
}

void RuntimeSession::unregisterClient(Client* client) {
    const std::weak_ptr<const int> lifetime = m_lifetime;
    const auto previous = m_clients.primaryCanvas();
    m_clients.unregisterClient(client);
    m_smartErase.removeSources(client);
    if (lifetime.expired()) {
        return;
    }
    m_smartErase.sync(m_runtime.get());
    if (lifetime.expired() || !previous || previous->client != client)
        return;
    // Compare providers directly. A callback may already have measured the
    // engine with the new font while the remaining views still have old drafts.
    if (const auto next = m_clients.primaryCanvas(); next && next->font != previous->font)
        refreshTextMetrics();
}

void RuntimeSession::syncChangedViewports(SnowChangedViewportList changedViewports,
                                          TextLayoutState layout) {
    if (changedViewports == nullptr) {
        return;
    }

    syncChangedViewportIds(snow_canvas_changed_viewports::idsFromList(changedViewports), layout);
}

void RuntimeSession::syncChangedViewportIds(std::vector<std::uint64_t> changedViewportIds,
                                            TextLayoutState layout) {
    const std::weak_ptr<const int> lifetime = m_lifetime;
    // Runtime commands (undo, redo and annotation batches)
    // can bypass the widget's presentation scope. Merge any layout changes before
    // a client synchronizes its display cache, even if the old bounds were culled.
    if (layout == TextLayoutState::Pending && handle() &&
        snow_runtime_arrow_text_count(handle()) != 0) {
        if (const auto canvas = m_clients.primaryCanvas()) {
            const auto measured = measureArrowText(handle(), m_fonts, canvas->font);
            if (!measured.success) {
                qWarning("Unable to measure canvas labels before publishing a document change");
                return;
            }
            const auto ids =
                snow_canvas_changed_viewports::idsFromList(measured.changedViewports.get());
            changedViewportIds.insert(changedViewportIds.end(), ids.begin(), ids.end());
        }
    }
    m_smartErase.sync(m_runtime.get());
    if (lifetime.expired()) {
        return;
    }
    m_clients.syncChangedViewports(std::move(changedViewportIds));
}

bool RuntimeSession::reorientDocument(const QTransform& transform,
                                      const std::function<bool()>& commitGeometry) {
    const auto orientation = SnowCanvasOrientation::fromTransform(transform);
    if (!orientation)
        return false;
    ScopedRuntimeHandle replacement;
    if (snow_runtime_reoriented_document_session(handle(), orientation->turns(),
                                                 orientation->mirrored(), transform.dx(),
                                                 transform.dy(), replacement.outParam()) != SNOW_OK)
        return false;
    applyDrawingPolicy(replacement.get(), m_config);
    return replaceRuntime(std::move(replacement), {m_fonts.snapshot, std::nullopt}, commitGeometry);
}

bool RuntimeSession::replaceRuntime(ScopedRuntimeHandle replacement, RenderFonts fonts,
                                    const std::function<bool()>& commitGeometry) {
    if (replacement.get() == nullptr) {
        return false;
    }

    const std::weak_ptr<const int> lifetime = m_lifetime;
    if (m_creationPreferences) {
        ScopedChangedViewportList changes;
        if (snow_runtime_set_text_and_arrow_creation_styles_ex(
                replacement.get(), &*m_creationPreferences, changes.outParam()) != SNOW_OK)
            return false;
    }
    // Measure before attaching the first viewport so no client can see the saved
    // estimates. Headless sessions defer this work until an actual render.
    if (const auto canvas = m_clients.primaryCanvas();
        canvas && !measureArrowText(replacement.get(), fonts, canvas->font).success)
        return false;
    const auto previousGeneration = m_replacementGeneration;
    if (commitGeometry &&
        (!commitGeometry() || lifetime.expired() || previousGeneration != m_replacementGeneration))
        return false;
    const auto replacementGeneration = ++m_replacementGeneration;
    const auto isCurrent = [this, lifetime, replacementGeneration] {
        return !lifetime.expired() && m_replacementGeneration == replacementGeneration;
    };
    m_smartErase.reset();
    if (lifetime.expired()) {
        return false;
    }
    const SnowRuntime runtime = replacement.get();
    const ClientRegistry::DetachedClients detachedClients =
        m_clients.detachForRuntimeReplacement(isCurrent);
    if (!isCurrent()) {
        return false;
    }
    m_runtime = leaseRuntime(std::move(replacement));
    m_fonts = std::move(fonts);
    // Imported runtimes can reuse a revision number with entirely different content.
    m_fingerprint.reset();
    const auto replacementLease = m_runtime;
    m_clients.attachAfterRuntimeReplacement(detachedClients, runtime, isCurrent);
    if (!isCurrent()) {
        return false;
    }
    if (m_runtime.get() != runtime) {
        return false;
    }
    m_smartErase.sync(runtime);
    return true;
}

void RuntimeSession::destroyRuntimeAsync() {
    // Active presentation scopes keep the retired engine alive until they unwind.
    m_runtime.reset();
    m_fingerprint.reset();
    clearDrawingCachesForCurrentThread();
}

} // namespace snow_canvas_runtime
