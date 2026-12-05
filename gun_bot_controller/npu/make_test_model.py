"""Tiny int8 CNN (random weights) to prove the Ethos-U65 path end to end.

Not a useful model: the point is a TFLite file Vela maps onto the NPU
(conv/relu/pool/fc, all int8). Input 1x96x96x3, output 8 logits.
    python make_test_model.py            -> npu_test_int8.tflite
    vela npu_test_int8.tflite --accelerator-config ethos-u65-256 \
         --system-config Ethos_U65_High_End --memory-mode Shared_Sram
"""
import numpy as np
import tensorflow as tf

rng = np.random.default_rng(1)
def w(*shape):
    return tf.constant(rng.normal(0, 0.2, shape).astype(np.float32))

W1, B1 = w(3, 3, 3, 16), tf.zeros([16])
W2, B2 = w(3, 3, 16, 32), tf.zeros([32])
W3, B3 = w(3, 3, 32, 64), tf.zeros([64])
WF, BF = w(64, 8), tf.zeros([8])

@tf.function(input_signature=[tf.TensorSpec([1, 96, 96, 3], tf.float32)])
def net(x):
    for W, B in ((W1, B1), (W2, B2), (W3, B3)):
        x = tf.nn.relu(tf.nn.bias_add(tf.nn.conv2d(x, W, 2, "SAME"), B))
    x = tf.reduce_mean(x, axis=[1, 2])
    return tf.matmul(x, WF) + BF

def rep():
    for _ in range(50):
        yield [np.random.rand(1, 96, 96, 3).astype(np.float32)]

c = tf.lite.TFLiteConverter.from_concrete_functions([net.get_concrete_function()], net)
c.optimizations = [tf.lite.Optimize.DEFAULT]
c.representative_dataset = rep
c.target_spec.supported_ops = [tf.lite.OpsSet.TFLITE_BUILTINS_INT8]
c.inference_input_type = tf.int8
c.inference_output_type = tf.int8
open("npu_test_int8.tflite", "wb").write(c.convert())
print("wrote npu_test_int8.tflite")
