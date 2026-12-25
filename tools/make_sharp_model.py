"""Makes models\\faces\\sharp_0.onnx from Real-ESRGAN's small network (realesr-general-x4v3.pth), prepared for the NPU.

  python -I make_sharp_model.py <realesr-general-x4v3.pth> <output folder> <picture of a face or ->      (the python that made the other faces: onnxruntime-qnn 2.9)

In: the game's square of 160x160 around a face, bytes. Out: 12 half floats for each of its pixels (2x2 new ones of each
colour), what the network adds to the pixel itself. The graphics card does the rest (faces.hlsl, sharpen; here finish):
from that to what differs from the plainly enlarged square, in the shape of a head. That took the NPU 2.4 ms.
"""
import os, sys, time
import numpy as np, torch, torch.nn as nn, torch.nn.functional as F
import onnxruntime as ort, onnxruntime_qnn as qnn
WEIGHTS, OUT, PICTURE = sys.argv[1:4]
IN, SIZE = 160, 320

def cubic(d, a=-.5):
    d = abs(d)
    return (a + 2) * d ** 3 - (a + 3) * d ** 2 + 1 if d < 1 else a * d ** 3 - 5 * a * d ** 2 + 8 * a * d - 4 * a if d < 2 else 0
class Sharp(nn.Module):
    def __init__(s, path):
        super().__init__()
        w, parts = torch.load(path, map_location='cpu', weights_only=True)['params'], []
        for i in range(max(int(k.split('.')[1]) for k in w) + 1):
            k = w[f'body.{i}.weight']
            if k.dim() == 4:
                c = nn.Conv2d(k.shape[1], k.shape[0], 3, padding=1)
                c.weight.data, c.bias.data = k.float().clone(), w[f'body.{i}.bias'].float().clone()
            else:
                c = nn.PReLU(k.numel())
                c.weight.data = k.float().clone()
            parts.append(c)
        # Its answer is 4x4 for each pixel; the game's is 2x2, their averages. That is worked into the last step's weights.
        last, small = parts[-1], nn.Conv2d(parts[-1].in_channels, 12, 3, padding=1)
        group = lambda v: v.reshape(3, 2, 2, 2, 2, *v.shape[1:]).mean((2, 4)).reshape(12, *v.shape[1:])
        small.weight.data, small.bias.data = group(last.weight.data), group(last.bias.data)
        s.exact, s.body = nn.Sequential(*parts), nn.Sequential(*parts[:-1], small)
        tap = [torch.tensor([cubic(i - 2 - at) for i in range(5)]) for at in (-.25, .25)]     # the four new pixels of each old one
        k = torch.stack([torch.outer(y, x) for y in tap for x in tap])[:, None]
        s.register_buffer('twice', k.repeat(3, 1, 1, 1))
        itself = torch.zeros_like(s.twice)
        itself[:, :, 2, 2] = 1
        s.register_buffer('itself', itself)
        y, x = torch.meshgrid((torch.arange(SIZE) + .5) / SIZE, (torch.arange(SIZE) + .5) / SIZE, indexing='ij')
        t = ((y - .34) / .28).clamp(0, 1)
        t = t * t * (3 - 2 * t)
        s.register_buffer('mask', ((2.4 - .8 * t) * (1 - ((x - .5).abs() / (.485 - .03 * t)) ** (4 - 2 * t) - ((y - .48).abs() / .475) ** (4 - 2 * t))).clamp(0, 1)[..., None])
    def forward(s, x): return s.body((x.float() / 255).permute(2, 0, 1)[None])[0].half()
    def finish(s, x, y):                                    # as the graphics card does it
        x = (x.float() / 255).permute(2, 0, 1)[None]
        base = F.conv2d(F.pad(x, (2, 2, 2, 2), mode='replicate'), s.itself - s.twice, groups=3)
        return F.pixel_shuffle(y.float()[None] + base, 2)[0].permute(1, 2, 0) * s.mask
    def slowly(s, x):                                       # the same as the network was made, to compare with
        x = (x.float() / 255).permute(2, 0, 1)[None]
        full = F.pixel_shuffle(s.exact(x), 4) + F.interpolate(x, scale_factor=4, mode='nearest')
        plain = F.pixel_shuffle(F.conv2d(F.pad(x, (2, 2, 2, 2), mode='replicate'), s.twice, groups=3), 2)
        return (F.avg_pool2d(full, 2) - plain)[0].permute(1, 2, 0) * s.mask

m = Sharp(WEIGHTS).eval()
face = np.random.default_rng(1).integers(0, 255, (IN, IN, 3), np.uint8)
if PICTURE != '-':
    from PIL import Image
    face = np.asarray(Image.open(PICTURE).convert('RGB').resize((IN, IN))).copy()
raw, done = os.path.join(OUT, 'raw.onnx'), os.path.join(OUT, 'sharp_0.onnx')
os.makedirs(OUT, exist_ok=True)
x = torch.from_numpy(face)
torch.onnx.export(m, (x,), raw, input_names=['x'], output_names=['y'], opset_version=17, dynamo=False)
ort.set_default_logger_severity(3)
ort.register_execution_provider_library('QNNExecutionProvider', qnn.get_library_path())
# X1=1: for the first Snapdragon X (NPU v73) instead of this computer's. They run on X2 as well.
X1 = {'htp_arch': '73', 'soc_model': '60', 'enable_htp_cross_device_prepare': '1'} if os.environ.get('X1') else {}
def session(path, context=None):
    o = ort.SessionOptions()
    o.add_session_config_entry('session.disable_cpu_ep_fallback', '1')
    if context:
        if os.path.exists(context): os.remove(context)
        for key, value in (('ep.context_enable', '1'), ('ep.context_embed_mode', '1'), ('ep.context_file_path', context)): o.add_session_config_entry(key, value)
    npu = [d for d in ort.get_ep_devices() if d.ep_name == 'QNNExecutionProvider' and d.device.type == ort.OrtHardwareDeviceType.NPU]
    o.add_provider_for_devices(npu, {'backend_path': qnn.get_qnn_htp_path(), 'htp_performance_mode': 'burst', 'htp_graph_finalization_optimization_mode': '3', 'vtcm_mb': '8', **X1})
    return ort.InferenceSession(path, sess_options=o)
session(raw, done)
if X1:
    os.remove(raw)
    sys.exit(f'sharp: made for X1, {os.path.getsize(done) / 1e6:.1f} MB')
s, t = session(done), []
for _ in range(100):
    a = time.perf_counter()
    y = s.run(None, {'x': face})[0]
    t.append((time.perf_counter() - a) * 1000)
with torch.no_grad(): want, got = m.slowly(x).numpy(), m.finish(x, torch.from_numpy(y)).numpy()
print(f'sharp: {os.path.getsize(done) / 1e6:.1f} MB, {np.median(t):.2f} ms, one in ten above {np.percentile(t, 90):.2f}; {y.shape} {y.dtype}; adds {np.abs(want).mean() * 255:.2f} of 255, the NPU differs {np.abs(got - want).mean() * 255:.3f}, at most {np.abs(got - want).max() * 255:.1f}')
os.remove(raw)
