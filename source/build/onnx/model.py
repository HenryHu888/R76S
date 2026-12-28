#!/usr/bin/python3
"""Generate a tiny, redistributable RGB classifier and a cast probe for R76S."""
import itertools
import sys
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto as T, helper as h, numpy_helper
from onnx.reference import ReferenceEvaluator

# A 1x1 filter extracts each colour's excess over the other two.
filters = np.array([[2, -1, -1], [-1, 2, -1], [-1, -1, 2]], np.float32) / 512

# Fit a nearest-centroid head on synthetic, labelled primary-colour swatches.
# Equal nuisance channels allow a closed-form independent C implementation.
mu = []
for label in range(3):
    images = []
    for fg, bg in itertools.product([160, 192, 224], [16, 32, 48]):
        rgb = np.full(3, bg, np.float32)
        rgb[label] = fg
        images.append(rgb)
    mu.append(np.maximum(np.array(images) @ filters.T, 0).mean(axis=0))
mu = np.array(mu)
assert np.array_equal(mu, np.eye(3, dtype=np.float32) * 0.625)
# Softmax(-4 * squared distance) with the common -4 * ||x||^2 cancelled.
weight = 8 * mu.T
bias = -4 * (mu * mu).sum(axis=1)
init = [numpy_helper.from_array(arr, name) for arr, name in (
    (filters.reshape((3, 3, 1, 1)), "filters"),
    (weight, "weights"), (bias, "bias"))]
shape = [1, 16, 16, 3]
nodes = [
    h.make_node("Cast", ["frame"], ["f32"], to=T.FLOAT),
    h.make_node("Cast", ["f32"], ["f16"], to=T.FLOAT16),
    h.make_node("Cast", ["f16"], ["pixels"], to=T.FLOAT),
    h.make_node("Transpose", ["pixels"], ["nchw"], perm=[0, 3, 1, 2]),
    h.make_node("Conv", ["nchw", "filters"], ["signal"], kernel_shape=[1, 1]),
    h.make_node("Relu", ["signal"], ["positive"]),
    h.make_node("GlobalAveragePool", ["positive"], ["pooled"]),
    h.make_node("Flatten", ["pooled"], ["features"], axis=1),
    h.make_node("Gemm", ["features", "weights", "bias"], ["logits"]),
    h.make_node("Softmax", ["logits"], ["probabilities"], axis=1),
]
graph = h.make_graph(
    nodes, "r76s_rgb_centroid",
    [h.make_tensor_value_info("frame", T.UINT8, shape)],
    [h.make_tensor_value_info("probabilities", T.FLOAT, [1, 3]),
     h.make_tensor_value_info("pixels", T.FLOAT, shape)], init)
model = h.make_model(graph, ir_version=8, opset_imports=[h.make_opsetid("", 13)],
                     producer_name="r76s")
h.set_model_props(model, {"probabilities": "r76s-rgb-scores", "pixels": "r76s-rgb-roundtrip"})
onnx.checker.check_model(model, full_check=True)
# Exercise both outputs with an independent ONNX interpreter at build time.
reference = ReferenceEvaluator(model)
for rgb in [[192, 16, 16], [11, 205, 21], [13, 89, 160], [0, 0, 0], [255, 255, 255]]:
    x = np.full(shape, rgb, np.uint8)
    probs, pixels = reference.run(None, {"frame": x})
    expected = np.exp(-4 * ((mu - np.maximum(filters @ rgb, 0))**2).sum(axis=1))
    np.testing.assert_allclose(probs[0], expected / expected.sum(), atol=2e-6)
    np.testing.assert_array_equal(pixels, x)
Path(sys.argv[1]).write_bytes(model.SerializeToString(deterministic=True))
