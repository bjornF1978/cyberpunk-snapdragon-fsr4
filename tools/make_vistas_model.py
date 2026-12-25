"""Makes models\\faces\\vistas_0.onnx from HyPER-GAN's network trained on photos of real streets (Mapillary Vistas).

  python -I make_vistas_model.py <gta2vistas.pth> <output folder> [<picture>]      (the python that made the faces: onnxruntime-qnn 2.9)

https://github.com/stefanos50/HyPER-GAN, MIT. In: the finished picture made small, 640x384, bytes, blue green red (as the
face finder gets it). Out: the network's picture, averaged to 160x96, half floats. The helper compares it with the game's and
gets how the colours were changed, as a line of the brightness for each part of the picture (a guided filter, spread here,
photo_look.h there); the graphics card lays that on the sharp picture (final_scaler.hlsl), so nothing gets softer:
stops = slope * (log2(light + .02) + 3) + rest. The statistics on the NPU itself took 50 ms and came out wrong (half floats).
"""
import sys, time
import numpy as np, torch, torch.nn as nn, torch.nn.functional as F
WEIGHTS, OUT = sys.argv[1:3]
W, H, E = 640, 384, .02

class Res(nn.Module):
    def __init__(s, c):
        super().__init__(); s.block = nn.Sequential(nn.Conv2d(c, c, 3, 1, 1), nn.InstanceNorm2d(c), nn.ReLU(True), nn.Conv2d(c, c, 3, 1, 1), nn.InstanceNorm2d(c))
    def forward(s, x): return x + s.block(x)
class Net(nn.Module):
    def __init__(s, b):
        super().__init__(); R = lambda: nn.ReLU(True); N = nn.InstanceNorm2d; C = lambda a, c: nn.Conv2d(a, c, 4, 2, 1); T = lambda a, c: nn.ConvTranspose2d(a, c, 4, 2, 1)
        s.enc1 = nn.Sequential(C(3, b), R()); s.enc2 = nn.Sequential(C(b, b * 2), N(b * 2), R()); s.enc3 = nn.Sequential(C(b * 2, b * 4), N(b * 4), R())
        s.middle = nn.Sequential(*[Res(b * 4) for _ in range(4)])
        s.dec3 = nn.Sequential(T(b * 4, b * 2), N(b * 2), R()); s.dec2 = nn.Sequential(T(b * 4, b), N(b), R()); s.dec1 = nn.Sequential(T(b * 2, 3), nn.Tanh())
    def forward(s, x):
        e1 = s.enc1(x); e2 = s.enc2(e1); e3 = s.enc3(e2); d3 = s.dec3(s.middle(e3)); d2 = s.dec2(torch.cat([d3, e2], 1)); return s.dec1(torch.cat([d2, e1], 1))
def network(path):
    w = torch.load(path, map_location='cpu', weights_only=True)
    if not torch.is_tensor(next(iter(w.values()))): w = w.get('G') or w.get('state_dict') or next(iter(w.values()))
    m = Net(w['enc1.0.weight'].shape[0]); m.load_state_dict(w); return m.eval()

class Look(nn.Module):
    def __init__(s, net):
        super().__init__(); s.net = net
        with torch.no_grad():                    # it learnt red green blue: turned round in its first and last step
            net.enc1[0].weight.data = net.enc1[0].weight.data.flip(1); t = net.dec1[0]; t.weight.data = t.weight.data.flip(1); t.bias.data = t.bias.data.flip(0)
    def forward(s, picture):
        y = (s.net(picture.float().permute(0, 3, 1, 2) / 127.5 - 1) + 1) / 2
        return F.avg_pool2d(y, 4).permute(0, 2, 3, 1)[0].half()

LIGHT = np.array([.0722, .7152, .2126], 'f4')
def spread(x, y):                                # x: 640x384 bytes, y: the answer. 160x96 slopes, and the rest under them
    x = x.astype('f4').reshape(H // 4, 4, W // 4, 4, 3).mean((1, 3)) / 255; y = y.astype('f4')
    def box(v):
        v = np.pad(v, ((3, 3), (3, 3), (0, 0)), mode='edge'); c = np.cumsum(np.pad(v, ((1, 0), (0, 0), (0, 0))), 0); v = (c[7:] - c[:-7]) / 7
        c = np.cumsum(np.pad(v, ((0, 0), (1, 0), (0, 0))), 1); return (c[:, 7:] - c[:, :-7]) / 7
    g = np.log2(x @ LIGHT + E)[..., None] + 3; k = np.log2(np.maximum(y, 0) + E) - np.log2(x + E); mg, mk = box(g), box(k)
    a = (box(k * g) - mk * mg) / (box(g * g) - mg * mg + .05); return np.concatenate([box(a), box(mk - a * mg)])

def lay(sharp, y):                                # what the graphics card does; sharp: h x w x 3, blue green red, 0 to 1
    h, w = sharp.shape[:2]; y = torch.from_numpy(y.astype('f4'))[..., :3].permute(2, 0, 1)
    up = lambda q: F.interpolate(q[None], (h, w), mode='bilinear', align_corners=False)[0].permute(1, 2, 0).numpy()
    g = np.log2(sharp @ np.array([.0722, .7152, .2126], 'f4') + E) + 3
    return np.clip((sharp + E) * 2 ** (up(y[:, :96]) * g[..., None] + up(y[:, 96:])) - E, 0, 1)

if __name__ == '__main__':
    m = Look(network(WEIGHTS)).eval(); x = np.random.default_rng(1).integers(0, 255, (1, H, W, 3), np.uint8)
    if len(sys.argv) > 3:
        from PIL import Image
        x = np.asarray(Image.open(sys.argv[3]).convert('RGB').resize((W, H), Image.BOX))[None, :, :, ::-1].copy()
    path = OUT + '/vistas_0.onnx'
    torch.onnx.export(m, torch.from_numpy(x), path, input_names=['picture'], output_names=['y'], opset_version=17, dynamo=False)
    with torch.no_grad(): right = m(torch.from_numpy(x)).float().numpy()
    import onnxruntime as ort, onnxruntime_qnn as qnn
    ort.set_default_logger_severity(3); ort.register_execution_provider_library('QNNExecutionProvider', qnn.get_library_path())
    so = ort.SessionOptions(); so.add_session_config_entry('session.disable_cpu_ep_fallback', '1')
    d = [d for d in ort.get_ep_devices() if d.ep_name == 'QNNExecutionProvider' and d.device.type == ort.OrtHardwareDeviceType.NPU]
    so.add_provider_for_devices(d, {'backend_path': qnn.get_qnn_htp_path(), 'htp_performance_mode': 'sustained_high_performance', 'htp_graph_finalization_optimization_mode': '3', 'vtcm_mb': '8'})
    s = ort.InferenceSession(path, sess_options=so); T = []
    for _ in range(60): t = time.perf_counter(); y = s.run(None, {'picture': x})[0]; T.append((time.perf_counter() - t) * 1000)
    print('made', path, y.shape, y.dtype, '| NPU %.1f ms, off by %.5f of 1' % (np.median(T), np.abs(y - right).mean()))
