#include "GStreamerLogging.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QList>
#include <QtCore/QMutex>
#include <QtCore/QSettings>
#include <QtCore/QString>
#include <QtCore/QTimer>
#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

#include "AppSettings.h"
#include "GStreamer.h"
#include "GStreamerHelpers.h"
#include "QGCLoggingCategory.h"

QGC_LOGGING_CATEGORY(GStreamerLoggingLog, "Video.GStreamer.GStreamerLogging")
QGC_LOGGING_CATEGORY_ON(GStreamerAPILog, "Video.GStreamer.GStreamerAPI")
QGC_LOGGING_CATEGORY(GStreamerDecoderRanksLog, "Video.GStreamer.DecoderRanks")

namespace {

std::atomic_bool g_externalPluginLoaderFailed = false;

// WebRTC trace after a WHEP error (traceWhepAfterError): these categories at INFO, for this long after the last error
constexpr const char* kWhepTraceCategories[] = {"webrtcbin", "rtph264depay", "h264parse", "rtph265depay", "h265parse"};
constexpr int kWhepTraceMs = 60000;

// Read by qtGstLog on every message without the lock
std::atomic_bool g_whepTraceOn = false;

struct WhepTrace
{
    QMutex mutex;
    quint64 generation = 0;
    QList<std::pair<GstDebugCategory*, GstDebugLevel>> saved;  ///< thresholds before the trace, restored after it
};

WhepTrace& whepTrace()
{
    static WhepTrace s_trace;
    return s_trace;
}

bool isWhepTraceCategory(GstDebugCategory* category)
{
    const gchar* const name = gst_debug_category_get_name(category);
    return std::any_of(std::begin(kWhepTraceCategories), std::end(kWhepTraceCategories),
                       [name](const char* traced) { return g_strcmp0(name, traced) == 0; });
}

void endWhepTrace(quint64 generation)
{
    WhepTrace& trace = whepTrace();
    QMutexLocker locker(&trace.mutex);
    if (!g_whepTraceOn.load() || (generation != trace.generation)) {
        return;  // a later error keeps it on
    }
    for (const auto& [category, level] : std::as_const(trace.saved)) {
        gst_debug_category_set_threshold(category, level);
    }
    trace.saved.clear();
    g_whepTraceOn = false;
    qCWarning(GStreamerLoggingLog) << "WHEP: GStreamer trace off";
}

void glib_print_handler(const gchar* string)
{
    qCInfo(GStreamerLoggingLog) << string;
}

void glib_printerr_handler(const gchar* string)
{
    qCWarning(GStreamerLoggingLog) << string;
}

void glib_log_handler(const gchar* log_domain, GLogLevelFlags log_level, const gchar* message, gpointer user_data)
{
    Q_UNUSED(user_data);
    const QString domain = log_domain ? QString::fromUtf8(log_domain) : QStringLiteral("GLib");
    const QString msg = QString::fromUtf8(message);

    if (msg.contains(QStringLiteral("External plugin loader failed"), Qt::CaseInsensitive)) {
        g_externalPluginLoaderFailed.store(true);
    }

    if (msg.contains(QStringLiteral("pygobject initialization failed"), Qt::CaseInsensitive)) {
        qCDebug(GStreamerLoggingLog) << domain << msg;
        return;
    }

    switch (log_level & G_LOG_LEVEL_MASK) {
        case G_LOG_LEVEL_ERROR:
        case G_LOG_LEVEL_CRITICAL:
            qCCritical(GStreamerLoggingLog) << domain << msg;
            break;
        case G_LOG_LEVEL_WARNING:
            qCWarning(GStreamerLoggingLog) << domain << msg;
            break;
        case G_LOG_LEVEL_MESSAGE:
        case G_LOG_LEVEL_INFO:
            qCInfo(GStreamerLoggingLog) << domain << msg;
            break;
        case G_LOG_LEVEL_DEBUG:
        default:
            qCDebug(GStreamerLoggingLog) << domain << msg;
            break;
    }
}

}  // anonymous namespace

namespace GStreamer {

void resetExternalPluginLoaderFailure()
{
    g_externalPluginLoaderFailed.store(false);
}

bool didExternalPluginLoaderFail()
{
    return g_externalPluginLoaderFailed.load();
}

void redirectGLibLogging()
{
    g_set_print_handler(glib_print_handler);
    g_set_printerr_handler(glib_printerr_handler);
    g_log_set_default_handler(glib_log_handler, nullptr);
}

void qtGstLog(GstDebugCategory* category, GstDebugLevel level, const gchar* file, const gchar* function, gint line,
              GObject* object, GstDebugMessage* message, gpointer data)
{
    Q_UNUSED(data);

    if (level > gst_debug_category_get_threshold(category)) {
        return;
    }

    QMessageLogger log(file, line, function);

    struct GFree
    {
        void operator()(gchar* p) const { g_free(p); }
    };

    const std::unique_ptr<gchar, GFree> object_info(gst_info_strdup_printf("%" GST_PTR_FORMAT, object));

    // The log file keeps warnings only: the WHEP trace is written as warnings to get there
    if (g_whepTraceOn.load(std::memory_order_relaxed) && (level >= GST_LEVEL_FIXME) && (level <= GST_LEVEL_INFO) &&
        isWhepTraceCategory(category)) {
        log.warning(GStreamerAPILog, "%s %s %s", gst_debug_category_get_name(category), object_info.get(),
                    gst_debug_message_get(message));
        return;
    }

    switch (level) {
        case GST_LEVEL_ERROR:
            log.critical(GStreamerAPILog, "%s %s", object_info.get(), gst_debug_message_get(message));
            break;
        case GST_LEVEL_WARNING:
            log.warning(GStreamerAPILog, "%s %s", object_info.get(), gst_debug_message_get(message));
            break;
        case GST_LEVEL_FIXME:
        case GST_LEVEL_INFO:
            log.info(GStreamerAPILog, "%s %s", object_info.get(), gst_debug_message_get(message));
            break;
        case GST_LEVEL_DEBUG:
#ifdef QT_DEBUG
        // In release builds LOG/TRACE/MEMDUMP are intentionally dropped to reduce
        // noise. Only debug builds route these verbose levels through Qt logging.
        case GST_LEVEL_LOG:
        case GST_LEVEL_TRACE:
        case GST_LEVEL_MEMDUMP:
#endif
            log.debug(GStreamerAPILog, "%s %s", object_info.get(), gst_debug_message_get(message));
            break;
        default:
            break;
    }
}

void configureDebugLogging()
{
    gst_debug_remove_log_function(gst_debug_log_default);
    gst_debug_remove_log_function(GStreamer::qtGstLog);
    gst_debug_add_log_function(GStreamer::qtGstLog, nullptr, nullptr);

    if (!qEnvironmentVariableIsEmpty("GST_DEBUG")) {
        return;
    }

    QSettings settings;
    if (settings.contains(AppSettings::gstDebugLevelName)) {
        const int level =
            std::clamp(settings.value(AppSettings::gstDebugLevelName).toInt(), 0, static_cast<int>(GST_LEVEL_MEMDUMP));
        gst_debug_set_default_threshold(static_cast<GstDebugLevel>(level));
    }
}

void setDebugLevel(int level)
{
    if (!gst_is_initialized()) {
        return;
    }
    const int clamped = std::clamp(level, 0, static_cast<int>(GST_LEVEL_MEMDUMP));
    gst_debug_set_default_threshold(static_cast<GstDebugLevel>(clamped));
    qCDebug(GStreamerLoggingLog) << "GStreamer debug threshold set to" << clamped;
}

void traceWhepAfterError()
{
    if (!gst_is_initialized()) {
        return;
    }
    WhepTrace& trace = whepTrace();
    quint64 generation = 0;
    {
        QMutexLocker locker(&trace.mutex);
        generation = ++trace.generation;
        if (!g_whepTraceOn.load()) {
            // Raised only where lower, so that a GST_DEBUG given by hand stays as it was
            GSList* const categories = gst_debug_get_all_categories();
            for (GSList* item = categories; item; item = item->next) {
                auto* const category = static_cast<GstDebugCategory*>(item->data);
                const GstDebugLevel level = gst_debug_category_get_threshold(category);
                if (isWhepTraceCategory(category) && (level < GST_LEVEL_INFO)) {
                    trace.saved.append({category, level});
                    gst_debug_category_set_threshold(category, GST_LEVEL_INFO);
                }
            }
            g_slist_free(categories);
            g_whepTraceOn = true;
            qCWarning(GStreamerLoggingLog).noquote()
                << QStringLiteral(
                       "WHEP: GStreamer trace on (webrtcbin, H.264/H.265 depayloaders and parsers at level 4) until %1 s after "
                       "the last error")
                       .arg(kWhepTraceMs / 1000);
        }
    }
    // The timer lives on the GUI thread; the error comes on a streaming thread
    if (QCoreApplication* const app = QCoreApplication::instance()) {
        QMetaObject::invokeMethod(
            app,
            [generation]() {
                QTimer::singleShot(kWhepTraceMs, QCoreApplication::instance(),
                                   [generation]() { endWhepTrace(generation); });
            },
            Qt::QueuedConnection);
    }
}

void logDecoderRanks()
{
    GList* factories = gst_element_factory_list_get_elements(
        static_cast<GstElementFactoryListType>(GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO),
        GST_RANK_NONE);

    if (!factories) {
        qCDebug(GStreamerDecoderRanksLog) << "No video decoder factories found";
        return;
    }

    factories = g_list_sort(factories, [](gconstpointer lhs, gconstpointer rhs) -> gint {
        const guint lhsRank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(lhs));
        const guint rhsRank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(rhs));
        if (lhsRank != rhsRank) {
            return (lhsRank > rhsRank) ? -1 : 1;
        }
        return g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(lhs)),
                         gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(rhs)));
    });

    qCDebug(GStreamerDecoderRanksLog) << "Video decoder ranks:";
    for (GList* node = factories; node != nullptr; node = node->next) {
        GstElementFactory* factory = GST_ELEMENT_FACTORY(node->data);
        GstPluginFeature* feature = GST_PLUGIN_FEATURE(factory);
        const gchar* featureName = gst_plugin_feature_get_name(feature);
        const guint rank = gst_plugin_feature_get_rank(feature);
        const gchar* klass = gst_element_factory_get_klass(factory);
        const bool isHw = GStreamer::isHardwareDecoderFactory(factory);

        GstPlugin* plugin = gst_plugin_feature_get_plugin(feature);
        const gchar* pluginName = plugin ? gst_plugin_get_name(plugin) : "?";

        qCDebug(GStreamerDecoderRanksLog).noquote()
            << QStringLiteral("  [%1] %2/%3 rank=%4 (%5)")
                   .arg(isHw ? QStringLiteral("HW") : QStringLiteral("SW"), QString::fromUtf8(pluginName),
                        QString::fromUtf8(featureName))
                   .arg(rank)
                   .arg(QString::fromUtf8(klass));

        if (plugin) {
            gst_object_unref(plugin);
        }
    }

    gst_plugin_feature_list_free(factories);
}

}  // namespace GStreamer
