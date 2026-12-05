#!/usr/bin/env python3
"""Run a Vela-compiled int8 TFLite model on the i.MX93 Ethos-U65 and check it
against the same network on the CPU.

    npu_infer.py npu_test_int8_vela.tflite npu_test_int8.tflite

Needs on the board: tflite_runtime, /usr/lib/libethosu_delegate.so,
/dev/ethosu0 (run as root), ethosu firmware (kernel driver loads it).
"""
import sys
import time

import numpy as np
import tflite_runtime.interpreter as tflite

vela_model, cpu_model = sys.argv[1], sys.argv[2]
N = 50

def run(model, delegates):
    it = tflite.Interpreter(model_path=model, experimental_delegates=delegates)
    it.allocate_tensors()
    inp, out = it.get_input_details()[0], it.get_output_details()[0]
    rng = np.random.default_rng(7)
    x = rng.integers(-128, 128, inp["shape"], dtype=np.int8)
    it.set_tensor(inp["index"], x)
    it.invoke()  # warm-up (first call loads the command stream into the NPU)
    t0 = time.perf_counter()
    for _ in range(N):
        it.set_tensor(inp["index"], x)
        it.invoke()
    ms = (time.perf_counter() - t0) * 1000 / N
    return it.get_tensor(out["index"]).copy(), ms

cpu_out, cpu_ms = run(cpu_model, None)
npu_out, npu_ms = run(vela_model, [tflite.load_delegate("/usr/lib/libethosu_delegate.so")])
diff = np.abs(cpu_out.astype(int) - npu_out.astype(int))
print("CPU logits:", cpu_out.ravel().tolist(), f" {cpu_ms:.2f} ms/inference")
print("NPU logits:", npu_out.ravel().tolist(), f" {npu_ms:.2f} ms/inference")
print(f"max |CPU-NPU| = {diff.max()} (int8 steps); argmax CPU={cpu_out.argmax()} NPU={npu_out.argmax()}")
sys.exit(0 if diff.max() <= 2 and cpu_out.argmax() == npu_out.argmax() else 1)
