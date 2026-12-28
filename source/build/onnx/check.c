/* Exercise GStreamer's actual ONNX inference element and read every tensor.
 * The independent reference does not call ORT, ONNX, or a matrix library. */
#include <gst/analytics/gsttensormeta.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define SIDE 16u
#define NBYTES (SIDE * SIDE * 3u)
#define FRAMES 96u
#define DEFAULT_MODEL "/usr/share/r76s/samples/r76s-rgb.onnx"

static void make_frame(unsigned frame, guint8 *raw)
{
    for (unsigned i = 0; i < SIDE * SIDE; ++i) {
        for (unsigned c = 0; c < 3; ++c) {
            unsigned v;
            if (frame < 3)
                v = c == frame ? 192 : 32;
            else if (frame < 6)
                v = (frame - 3) * 127; /* Equal-channel ties. */
            else if (frame % 5 == 0)
                v = (i * (17 + c * 6) + frame * 31 + c * 71) & 255;
            else
                v = ((i * (3 + c * 4) + frame * 11 + c * 29) & 63)
                  + (c == frame % 3 ? 176 : 16);
            raw[3 * i + c] = (guint8)v;
        }
    }
}

static void reference(const guint8 *raw, double *probs)
{
    double means[3] = {0.0};
    for (unsigned i = 0; i < NBYTES; i += 3) {
        const int sum = raw[i] + raw[i+1] + raw[i+2];
        for (unsigned c = 0; c < 3; ++c) {
            const int excess = 3 * raw[i+c] - sum;
            if (excess > 0)
                means[c] += excess / (512.0 * SIDE * SIDE);
        }
    }
    double total = 0.0;
    for (unsigned label = 0; label < 3; ++label) {
        double d2 = 0.0;
        for (unsigned c = 0; c < 3; ++c) {
            double dx = means[c] - (label == c ? 0.625 : 0.0);
            d2 += dx * dx;
        }
        probs[label] = exp(-4.0 * d2);
        total += probs[label];
    }
    for (unsigned c = 0; c < 3; ++c)
        probs[c] /= total;
}

static gboolean extract(GstTensorMeta *meta, const char *id, const gsize *shape,
                        gsize rank, float *dst, gsize count)
{
    gint index = gst_tensor_meta_get_index_from_id(meta, g_quark_from_string(id));
    if (index < 0)
        return FALSE;
    const GstTensor *t = gst_tensor_meta_get(meta, (gsize)index);
    return t && t->data && t->num_dims == rank
        && t->data_type == GST_TENSOR_DATA_TYPE_FLOAT32
        && !memcmp(t->dims, shape, rank * sizeof(*shape))
        && gst_buffer_get_size(t->data) == count * sizeof(*dst)
        && gst_buffer_extract(t->data, 0, dst, count * sizeof(*dst)) == count * sizeof(*dst);
}

static gboolean check_sample(GstSample *sample, unsigned frame, const guint8 *raw,
                             double *max_error)
{
    const gsize score_shape[] = {1, 3}, pixel_shape[] = {1, SIDE, SIDE, 3};
    float scores[3], values[NBYTES];
    double expected[3];
    GstBuffer *buf = gst_sample_get_buffer(sample);
    GstTensorMeta *meta = buf ? gst_buffer_get_tensor_meta(buf) : NULL;
    if (!meta || meta->num_tensors != 2 ||
        !extract(meta, "r76s-rgb-scores", score_shape, 2, scores, 3) ||
        !extract(meta, "r76s-rgb-roundtrip", pixel_shape, 4, values, NBYTES)) {
        fprintf(stderr, "Missing or malformed ONNX output tensors, frame %u\n", frame);
        return FALSE;
    }
    for (unsigned i = 0; i < NBYTES; ++i) {
        if (values[i] != (float)raw[i]) {
            fprintf(stderr, "FP16 round trip mismatch at frame %u sample %u\n", frame, i);
            return FALSE;
        }
    }
    reference(raw, expected);
    for (unsigned c = 0; c < 3; ++c) {
        const double error = fabs((double)scores[c] - expected[c]);
        if (!isfinite(scores[c]) || error > 2e-5) {
            fprintf(stderr, "Frame %u class %u got %.9g expected %.9g\n",
                    frame, c, scores[c], expected[c]);
            return FALSE;
        }
        *max_error = fmax(*max_error, error);
    }
    return TRUE;
}

static void show_error(GstMessage *msg)
{
    if (!msg)
        return;
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *err = NULL;
        gst_message_parse_error(msg, &err, NULL);
        fprintf(stderr, "%s\n", err->message);
        g_clear_error(&err);
    }
    gst_message_unref(msg);
}

static int infer(const char *model, const char *level)
{
    GstElement *src = NULL, *net = NULL, *sink = NULL;
    GstBus *bus = NULL;
    GstSample *sample = NULL;
    GstMessage *end = NULL;
    int rc = 1;
    double max_error = 0;
    guint8 raw[NBYTES];
    GstElement *pipe = gst_pipeline_new("r76s-check");
    if (!pipe)
        goto done;
    bus = gst_element_get_bus(pipe);
    src = gst_element_factory_make("appsrc", "src");
    net = gst_element_factory_make("onnxinference", "model");
    sink = gst_element_factory_make("appsink", "sink");
    if (!src || !net || !sink || !bus)
        goto done;
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGB",
                                        "width", G_TYPE_INT, (int)SIDE,
                                        "height", G_TYPE_INT, (int)SIDE,
                                        "framerate", GST_TYPE_FRACTION, 25, 1, NULL);
    g_object_set(src, "caps", caps, "format", GST_FORMAT_TIME, NULL);
    gst_caps_unref(caps);
    g_object_set(sink, "sync", FALSE, NULL);
    /* onnxinference queries the model dimensions during pad linking. */
    gst_util_set_object_arg(G_OBJECT(net), "execution-provider", "cpu");
    gst_util_set_object_arg(G_OBJECT(net), "input-image-format", "hwc");
    gst_util_set_object_arg(G_OBJECT(net), "optimization-level", level);
    g_object_set(net, "model-file", model, NULL);
    int opt = -1, provider = -1, layout = -1;
    g_object_get(net, "optimization-level", &opt, "execution-provider", &provider,
                 "input-image-format", &layout, NULL);
    if (provider || layout || opt != (strcmp(level, "enable-all") == 0 ? 3 : 0))
        goto done;
    gst_object_ref_sink(src);
    gst_object_ref_sink(net);
    gst_object_ref_sink(sink);
    gst_bin_add_many(GST_BIN(pipe), src, net, sink, NULL);
    if (!gst_element_link_many(src, net, sink, NULL)) {
        fprintf(stderr, "Cannot link GStreamer ONNX pipeline\n");
        goto done;
    }
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        goto done;
    for (unsigned n = 0; n < FRAMES; ++n) {
        make_frame(n, raw);
        GstBuffer *buf = gst_buffer_new_allocate(NULL, sizeof(raw), NULL);
        if (!buf)
            goto done;
        if (gst_buffer_fill(buf, 0, raw, sizeof(raw)) != sizeof(raw)) {
            gst_buffer_unref(buf);
            goto done;
        }
        GST_BUFFER_PTS(buf) = n * (GST_SECOND / 25);
        GST_BUFFER_DURATION(buf) = GST_SECOND / 25;
        if (gst_app_src_push_buffer(GST_APP_SRC(src), buf) != GST_FLOW_OK)
            goto done;
        sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND);
        if (!sample || !check_sample(sample, n, raw, &max_error))
            goto done;
        gst_sample_unref(sample);
        sample = NULL;
    }
    if (gst_app_src_end_of_stream(GST_APP_SRC(src)) != GST_FLOW_OK)
        goto done;
    end = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (!end || GST_MESSAGE_TYPE(end) != GST_MESSAGE_EOS)
        goto done;
    printf("PASS onnxinference provider=cpu opt=%s frames=%u scores=%u "
           "max_abs_error=%.9g fp16_roundtrip=%u\n",
           level, FRAMES, FRAMES * 3, max_error, FRAMES * NBYTES);
    rc = 0;
done:
    if (rc) {
        fprintf(stderr, "Failed GStreamer ONNX test (%s)\n", level);
        if (bus)
            show_error(gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR));
    }
    show_error(end);
    if (sample) gst_sample_unref(sample);
    if (pipe) gst_element_set_state(pipe, GST_STATE_NULL);
    if (bus) gst_object_unref(bus);
    if (sink) gst_object_unref(sink);
    if (net) gst_object_unref(net);
    if (src) gst_object_unref(src);
    if (pipe) gst_object_unref(pipe);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "Usage: r76s-onnx-check [r76s-rgb.onnx]\n");
        return 2;
    }
    const char *model = argc == 2 ? argv[1] : DEFAULT_MODEL;
    if (!g_file_test(model, G_FILE_TEST_IS_REGULAR)) {
        fprintf(stderr, "Missing ONNX test model\n");
        return 2;
    }
    gst_init(NULL, NULL);
    int rc = infer(model, "disable-all") || infer(model, "enable-all");
    gst_deinit();
    return rc;
}
