#pragma once

#include "snow_canvas_runtime_clients.h"
#include "snow_canvas_smart_erase.h"
#include "snow_canvas_ffi_handles.h"
#include "snow_canvas_text_measurement.h"
#include "snow_draw_engine.h"
#include "snow_draw_qt/snow_canvas_export_types.h"
#include "snow_draw_qt/snow_canvas_types.h"

#include <QByteArray>
#include <optional>
#include <vector>

class SnowCanvasRuntime;
enum class SnowCanvasRenderCacheScope;

namespace snow_canvas_runtime {

enum class OwnerDestructionPolicy {
    DetachClients,
    AbandonClientsAndDestroyAsync,
};

class RuntimeSession final {
  public:
    RuntimeSession();
    explicit RuntimeSession(const SnowCanvasRuntimeConfig& config);
    ~RuntimeSession();

    bool isValid() const;
    bool reset();
    bool reorientDocument(const QTransform& transform, const std::function<bool()>& commitGeometry);
    bool cloneDocumentSessionFrom(const RuntimeSession& source);
    QByteArray serializeDocumentSession() const;
    QByteArray serializeDocumentSnapshot() const;
    QByteArray documentCheckpoint() const;
    QByteArray documentFingerprint() const;
    QByteArray serializeSelectedDrawTemplate() const;
    bool restoreDocumentSession(const QByteArray& payload);
    bool restoreRenderSnapshot(const SnowCanvasRenderSnapshot& snapshot);
    QFont renderFont() const;
    void fontEnvironmentChanged(Client& source);
    bool prepareArrowText();
    QByteArray serializeDocumentHistory() const;
    bool restoreDocumentHistory(const QByteArray& payload);
    bool restoreDocumentHistoryPreservingEditorStyles(const QByteArray& payload);
    bool clearDocumentPreservingViewports();
    void clearRenderState(SnowCanvasRenderCacheScope scope);
    bool prepareForImageExport();
    bool setAutomaticallySelectNewlyCreatedElements(bool enabled);
    bool setAutomaticSelectionExcludedTools(const QSet<SnowCanvasTool>& tools);
    bool setQuickSelectionDisabledTools(const QSet<SnowCanvasTool>& tools);
    // Applies preferences to future creations and reapplies them on document replacement.
    bool setTextAndArrowCreationStyles(const SnowCanvasStyleDefaults& defaults);
    bool setSharedCreationColor(const std::optional<QColor>& color);
    void destroyAsync(SnowCanvasRuntime& owner);
    void destroyForOwnerDestruction(SnowCanvasRuntime& owner, OwnerDestructionPolicy policy);

    SnowRuntime handle() const;
    RuntimeLease retainHandle() const {
        return m_runtime;
    }
    snow_canvas_smart_erase::Coordinator& smartErase() {
        return m_smartErase;
    }
    void registerClient(Client* client);
    void unregisterClient(Client* client);
    void syncChangedViewports(SnowChangedViewportList changedViewports,
                              TextLayoutState layout = TextLayoutState::Pending);
    void syncChangedViewportIds(std::vector<std::uint64_t> changedViewportIds,
                                TextLayoutState layout = TextLayoutState::Pending);

  private:
    struct RenderFonts {
        // A snapshot supplies a fallback when there is no live canvas. The engine
        // can still hold metrics from a different, previously attached canvas.
        std::optional<QFont> snapshot;
        std::optional<QFont> measured;
    };
    void refreshTextMetrics();
    bool replaceRuntime(ScopedRuntimeHandle replacement, RenderFonts fonts,
                        const std::function<bool()>& commitGeometry = {});
    snow_canvas_commands::MutationResult measureArrowText(SnowRuntime runtime, RenderFonts& fonts,
                                                          const QFont& font);
    void destroyRuntimeAsync();

    SnowCanvasRuntimeConfig m_config;
    std::optional<SnowTextAndArrowCreationStyles> m_creationPreferences;
    RuntimeLease m_runtime;
    std::uint64_t m_replacementGeneration = 0;
    struct DocumentFingerprint {
        std::uint64_t revision;
        QByteArray digest;
    };
    mutable std::optional<DocumentFingerprint> m_fingerprint;
    ClientRegistry m_clients;
    RenderFonts m_fonts;
    snow_canvas_text_measurement::NaturalTextLayoutCache m_arrowLayouts;
    snow_canvas_smart_erase::Coordinator m_smartErase;
    std::shared_ptr<const int> m_lifetime = std::make_shared<const int>(0);
};

} // namespace snow_canvas_runtime
