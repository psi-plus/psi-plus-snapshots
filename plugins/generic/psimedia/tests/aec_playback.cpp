// SPDX-License-Identifier: LGPL-2.1-or-later
#include "pipeline.h"

#include <QCoreApplication>
#include <gst/gst.h>
#include <memory>

static bool checkPlayback(const QString &format, int rate)
{
    PsiMedia::PipelineContext pipeline;
    const auto caps = QStringLiteral("audio/x-raw,format=%1,rate=%2,channels=2,layout=interleaved").arg(format).arg(rate);
    const auto id = QStringLiteral("appsink name=output sync=false caps=\"%1\"").arg(caps);
    std::unique_ptr<PsiMedia::PipelineDeviceContext> device(
        PsiMedia::PipelineDeviceContext::create(&pipeline, id, PsiMedia::PDevice::AudioOut));
    if (!device) {
        g_printerr("Failed to create playback device\n");
        return false;
    }

    GstElement *source = gst_element_factory_make("appsrc", nullptr);
    if (!source)
        return false;
    gst_bin_add(GST_BIN(pipeline.element()), source);
    GstCaps *input = gst_caps_from_string("audio/x-raw,format=S16LE,rate=48000,channels=2,layout=interleaved");
    g_object_set(source, "caps", input, "format", GST_FORMAT_TIME, nullptr);
    gst_caps_unref(input);
    if (!gst_element_link(source, device->element())) {
        g_printerr("Failed to link playback source\n");
        return false;
    }

    GstElement *sink = gst_bin_get_by_name(GST_BIN(device->element()), "output");
    if (!sink)
        return false;
    GstSample *sample = nullptr;
    if (gst_element_set_state(pipeline.element(), GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE) {
        // Feed 100 ms of silent stereo PCM through the real playback bin.
        GstBuffer *buffer = gst_buffer_new_allocate(nullptr, 4800 * 4, nullptr);
        gst_buffer_memset(buffer, 0, 0, 4800 * 4);
        GST_BUFFER_PTS(buffer) = 0;
        GST_BUFFER_DURATION(buffer) = GST_SECOND / 10;
        GstFlowReturn flow = GST_FLOW_ERROR;
        g_signal_emit_by_name(source, "push-buffer", buffer, &flow);
        gst_buffer_unref(buffer);
        if (flow == GST_FLOW_OK)
            g_signal_emit_by_name(sink, "try-pull-sample", guint64(2 * GST_SECOND), &sample);
    }
    if (!sample) {
        GstBus *bus = gst_element_get_bus(pipeline.element());
        GstMessage *message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        if (message) {
            GError *error = nullptr;
            gchar *debug = nullptr;
            gst_message_parse_error(message, &error, &debug);
            g_printerr("Playback error: %s (%s)\n", error->message, debug ? debug : "");
            g_clear_error(&error);
            g_free(debug);
            gst_message_unref(message);
        }
        gst_object_unref(bus);
        g_printerr("No sample received\n");
    }
    gst_element_set_state(pipeline.element(), GST_STATE_NULL);
    gst_object_unref(sink);
    if (!sample)
        return false;
    GstCaps *expected = gst_caps_from_string(caps.toLatin1().constData());
    const bool ok = gst_caps_is_subset(gst_sample_get_caps(sample), expected)
        && gst_buffer_get_size(gst_sample_get_buffer(sample)) > 0;
    if (!ok) {
        gchar *actual = gst_caps_to_string(gst_sample_get_caps(sample));
        g_printerr("Unexpected or empty sample: %s\n", actual);
        g_free(actual);
    }
    gst_caps_unref(expected);
    gst_sample_unref(sample);
    return ok;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    gst_init(&argc, &argv);
    if (!gst_registry_check_feature_version(gst_registry_get(), "webrtcechoprobe", 1, 0, 0))
        g_print("Echo probe unavailable, testing playback without AEC\n");
    for (const auto &format : { QStringLiteral("S16LE"), QStringLiteral("F32LE") }) {
        for (int rate : { 48000, 44100 }) {
            if (!checkPlayback(format, rate)) {
                g_printerr("Playback failed for %s at %d Hz\n", qPrintable(format), rate);
                return 1;
            }
        }
    }
    return 0;
}
