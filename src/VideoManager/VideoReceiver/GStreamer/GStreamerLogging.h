#pragma once

#include <gst/gst.h>

namespace GStreamer {
void redirectGLibLogging();
void resetExternalPluginLoaderFailure();
bool didExternalPluginLoaderFail();

// Install qtGstLog as gst's log function and apply the persisted gstDebugLevel
// setting (unless GST_DEBUG is already set in the environment).
void configureDebugLogging();

// Diagnostics after a WebRTC (WHEP) error, kept while the WHEP path is being brought up: webrtcbin, rtph264depay
// and h264parse log at INFO into the log file (as warnings, the level the file keeps) until a minute after the last
// error, as GST_DEBUG=webrtcbin:4,rtph264depay:4,h264parse:4 would. Any thread.
void traceWhepAfterError();

// Diagnostic dump of installed video-decoder factories, sorted by rank, with
// HW/SW classification. No-op once the registry is empty.
void logDecoderRanks();

void qtGstLog(GstDebugCategory* category, GstDebugLevel level, const gchar* file, const gchar* function, gint line,
              GObject* object, GstDebugMessage* message, gpointer data);
}  // namespace GStreamer
