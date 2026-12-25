"""Compiles a network for the NPU of the first Snapdragon X (Hexagon v73). The answer runs on X2 as well.

  python -I compile_for_x1.py <network.onnx> <compiled.onnx>        (python with onnxruntime-qnn 2.9.0, on a Snapdragon X computer)

The photo look's network (make_vistas_model.py) goes through here. The face networks do it themselves, with X1=1.
"""
import os, sys, time
import onnxruntime as ort, onnxruntime_qnn as qnn

source, target = sys.argv[1:3]
ort.set_default_logger_severity(3)
ort.register_execution_provider_library('QNNExecutionProvider', qnn.get_library_path())
options = ort.SessionOptions()
for key, value in (('session.disable_cpu_ep_fallback', '1'), ('ep.context_enable', '1'), ('ep.context_embed_mode', '1'), ('ep.context_file_path', target)):
    options.add_session_config_entry(key, value)
npu = [d for d in ort.get_ep_devices() if d.ep_name == 'QNNExecutionProvider' and d.device.type == ort.OrtHardwareDeviceType.NPU]
# without the last one QNN silently ignores the two before it, and compiles for this computer
options.add_provider_for_devices(npu, {'backend_path': qnn.get_qnn_htp_path(), 'htp_graph_finalization_optimization_mode': '3', 'vtcm_mb': '8',
    'htp_arch': '73', 'soc_model': '60', 'enable_htp_cross_device_prepare': '1'})
start = time.time()
ort.InferenceSession(source, sess_options=options)
print(f'{target}: {time.time() - start:.0f} s, {os.path.getsize(target) / 1e6:.1f} MB')
