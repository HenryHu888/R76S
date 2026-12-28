/* SPDX-License-Identifier: MIT
 * Require actual linear NV12 DMABUF, hash visible bytes from driver metadata.
 * gst-plugins-base >= 1.24. Compare stdout (one SHA-256 per frame) to
 * ffmpeg -hwaccel none -i FILE -pix_fmt nv12 -f framehash -hash sha256 -.
 */
#include <gst/allocators/gstdmabuf.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <string.h>

static gboolean propose(GstAppSink *sink, GstQuery *q, gpointer data)
{
    (void)sink;
    (void)data;
    gst_query_add_allocation_meta(q, GST_VIDEO_META_API_TYPE, NULL);
    return TRUE;
}

static gboolean inspect(GstSample *sample, guint count)
{
    GstBuffer *buf = gst_sample_get_buffer(sample);
    GstCaps *caps = gst_sample_get_caps(sample);
    GstVideoMeta *meta = gst_buffer_get_video_meta(buf);
    const GstStructure *fields = gst_caps_get_structure(caps, 0);
    int width, height;
    GstMapInfo map;
    gboolean valid = TRUE;

    if (!gst_caps_features_contains(gst_caps_get_features(caps, 0),
                                    GST_CAPS_FEATURE_MEMORY_DMABUF) ||
        g_strcmp0(gst_structure_get_string(fields, "format"), "DMA_DRM") ||
        g_strcmp0(gst_structure_get_string(fields, "drm-format"), "NV12") ||
        !gst_structure_get_int(fields, "width", &width) ||
        !gst_structure_get_int(fields, "height", &height) ||
        width <= 0 || height <= 0 || (width | height) % 2 ||
        !meta || meta->n_planes != 2 || (guint)width > meta->width ||
        (guint)height > meta->height || gst_buffer_n_memory(buf) != 1)
        return FALSE;

    GstMemory *mem = gst_buffer_peek_memory(buf, 0);
    if (!gst_is_dmabuf_memory(mem) || gst_dmabuf_memory_get_fd(mem) < 0 ||
        !gst_buffer_map(buf, &map, GST_MAP_READ))
        return FALSE;
    if (!count)
        g_printerr("DMABUF NV12 visible=%dx%d buffer=%ux%u strides=%d,%d offsets=%"
                   G_GSIZE_FORMAT ",%" G_GSIZE_FORMAT " bytes=%" G_GSIZE_FORMAT "\n",
                   width, height, meta->width, meta->height, meta->stride[0],
                   meta->stride[1], meta->offset[0], meta->offset[1], map.size);

    GChecksum *sha = g_checksum_new(G_CHECKSUM_SHA256);
    for (guint p = 0; p < 2; p++) {
        guint rows = height >> p;
        guint64 end = (guint64)(rows - 1) * meta->stride[p] + width;

        if (meta->stride[p] < width || end > map.size ||
            meta->offset[p] > map.size - end) {
            valid = FALSE;
            break;
        }
        for (guint r = 0; r < rows; r++)
            g_checksum_update(sha, map.data + meta->offset[p] +
                              (gsize)r * meta->stride[p], width);
    }
    if (valid)
        g_print("%s\n", g_checksum_get_string(sha));
    g_checksum_free(sha);
    gst_buffer_unmap(buf, &map);
    return valid;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc != 3 || (strcmp(argv[1], "h264") && strcmp(argv[1], "h265"))) {
        g_printerr("Usage: %s h264|h265 FILE\n", argv[0]);
        return 2;
    }

    gchar *launch = g_strdup_printf("filesrc name=input ! %sparse ! v4l2sl%sdec ! "
        "video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format=NV12 ! "
        "appsink name=out sync=false max-buffers=1 enable-last-sample=false",
        argv[1], argv[1]);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    g_free(launch);
    if (err || !pipe) {
        g_printerr("%s\n", err ? err->message : "Cannot create pipeline");
        g_clear_error(&err);
        if (pipe)
            gst_object_unref(pipe);
        return 1;
    }
    GstElement *input = gst_bin_get_by_name(GST_BIN(pipe), "input");
    GstAppSink *out = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipe), "out"));
    GstAppSinkCallbacks callbacks = { .propose_allocation = propose };
    gst_app_sink_set_callbacks(out, &callbacks, NULL, NULL);
    g_object_set(input, "location", argv[2], NULL);
    gst_object_unref(input);
    gboolean ok = gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
    guint count = 0;
    while (ok) {
        GstSample *sample = gst_app_sink_try_pull_sample(out, 4 * GST_SECOND);
        if (!sample) {
            ok = count && gst_app_sink_is_eos(out);
            break;
        }
        ok = inspect(sample, count++);
        gst_sample_unref(sample);
    }
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    if (!msg || GST_MESSAGE_TYPE(msg) != GST_MESSAGE_EOS)
        ok = FALSE;
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        gst_message_parse_error(msg, &err, NULL);
        g_printerr("%s\n", err->message);
        g_clear_error(&err);
    }
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(out);
    gst_object_unref(pipe);
    g_printerr("%s %u frames\n", ok ? "EOS" : "FAIL", count);
    return ok ? 0 : 1;
}
