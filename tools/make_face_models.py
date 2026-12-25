"""Makes models\\faces\\find.onnx and cnn_*.onnx from YuNet (finds faces) and YaNR's CNN (the look), prepared for the NPU.

  python -I make_face_models.py <YaNR folder> <cnn_unet_fast package> <yunet.onnx> <output folder> <test picture or ->

YaNR's network is rewritten so that the NPU can run it fast, with the same answer: every pixel uses one expert of eight, and
the NPU cannot pick pixels, so all eight answer and are multiplied by 0 or 1. It is cut into pieces, which the helper runs in
the time that FSR 4 leaves. The files hold what the NPU's driver has made of the network, so that the game does not wait
minutes for it.

FACE_SIZE=128 makes the look smaller and faster (cnn_128): it still takes and gives the game's square of 160, and shrinks and
grows it itself. ONLY says what to make, by default find,cnn. X1=1 makes them for the first Snapdragon X, as in the package.
"""
import os, sys, time, types
import numpy as np, onnx, torch, torch.nn as nn, torch.nn.functional as F
import onnxruntime as ort, onnxruntime_qnn as qnn
sys.stdout.reconfigure(encoding='utf-8', errors='replace')
YANR, CNN, YUNET, OUT, PICTURE = sys.argv[1:6]
SIZE, CROP, FIND_W, FIND_H = int(os.environ.get('FACE_SIZE', 160)), 160, 640, 384     # CROP: the game's square

sys.path.insert(0, os.path.join(YANR, 'teacher'))
for module, names in (('nr_torch', ('DEVICE',)), ('nr_history', ('reproject_history', 'store_history')), ('nr_model', ('Model',)), ('nr_network', ('Network',))):
    m = types.ModuleType(module)            # these need an NVIDIA card and are not used here
    for n in names: setattr(m, n, None)
    sys.modules[module] = m
from run_image import build_features
from nr_package import load_student_package

def geometry(n):                            # theirs never goes below 320; everything here is a multiple of 4 at 160
    levels, v = [], n
    for i in range(6):
        v = (v + 1) // 2
        if i > 2: v = max((v + 3) // 4 * 4, 8)
        levels.append({'width': v, 'height': v, 'rows': v * v})
    return {'full_width': n, 'full_height': n, 'full_rows': n * n, 'levels': levels, 'vit_tokens': v * v, 'padded_vit_tokens': v * v}

LEVELS = ('full', 'd0', 'd1', 'd2', 'd3', 'd4', 'd5')
def head_shape(n):                          # the face and the hair, with a soft edge; the same numbers as in face_network.h
    y, x = np.mgrid[:n, :n] / n             # wide at the top, narrow at the chin
    t = np.clip((y - .34) / .28, 0, 1); t = t * t * (3 - 2 * t); power = 4 - 2 * t
    distance = (abs(x - .5) / (.485 - .03 * t)) ** power + (abs(y - .48) / .475) ** power
    return torch.from_numpy(np.clip((2.4 - .8 * t) * (1 - distance), 0, 1)[..., None].astype(np.float32))
def features(g, style, skin):               # YaNR's sixteen numbers per pixel, without the picture and the picture before
    f = build_features(np.zeros((SIZE, SIZE, 3), np.float32), g, 12345, style, 1., 1., skin, True).reshape(SIZE, SIZE, 16)
    f[..., 4:10] = 0
    return torch.from_numpy(f)
SPREAD = torch.cat([torch.zeros(3, 4), torch.eye(3), torch.eye(3), torch.zeros(3, 6)], 1)      # where those go
MASK = head_shape(CROP)
def sized(x, n): return x if x.shape[0] == n else F.interpolate(x.permute(2, 0, 1)[None], size=(n, n), mode='bilinear', align_corners=False)[0].permute(1, 2, 0)
def start(x): return sized(x, SIZE)         # the game's square at the network's size
def finish(x): return sized(x, CROP) * MASK     # and the answer back at the game's size, in the shape of a head

# YaNR's CNN: every pixel uses one expert of eight. Plain averages instead of GroupNorm, and all experts'
# answers times 0 or 1, since the NPU cannot pick pixels.
class Norm(nn.Module):
    def __init__(s, g):
        super().__init__()
        c, k = g.num_channels, g.num_channels // g.num_groups
        s.register_buffer('groups', torch.block_diag(*[torch.full((k, k), 1. / k)] * g.num_groups)[..., None, None])
        s.w, s.b, s.eps = nn.Parameter(g.weight[None, :, None, None].detach().clone()), nn.Parameter(g.bias[None, :, None, None].detach().clone()), g.eps
    def forward(s, x):
        d = x - F.conv2d(x.mean((2, 3), keepdim=True), s.groups)
        return d * (s.w / torch.sqrt(F.conv2d((d * d).mean((2, 3), keepdim=True), s.groups) + s.eps)) + s.b
class Experts(nn.Module):
    def __init__(s, f):
        super().__init__()
        s.router, s.a, s.b = f.router, nn.ModuleList(), nn.ModuleList()
        for e in f.bank:
            for to, linear in ((s.a, e[0]), (s.b, e[2])):
                c = nn.Conv2d(linear.in_features, linear.out_features, 1)
                c.weight.data, c.bias.data = linear.weight.data[..., None, None].clone(), linear.bias.data.clone()
                to.append(c)
        s.register_buffer('earlier', torch.tril(torch.ones(8, 8), -1)[..., None, None])
    def forward(s, x):
        p = s.router(x).softmax(1)
        best = (p >= p.amax(1, keepdim=True)).to(x.dtype)
        p = p * best * (1 - F.conv2d(best, s.earlier).clamp(0, 1))      # the first one if several are equal
        return sum(b(F.silu(a(x))) * p[:, i:i + 1] for i, (a, b) in enumerate(zip(s.a, s.b)))
def for_npu(m):
    for part in list(m.modules()):
        for n, c in list(part.named_children()):
            if isinstance(c, nn.GroupNorm): setattr(part, n, Norm(c))
            elif type(c).__name__ == 'ExpertFFN': setattr(part, n, Experts(c))
    return m
# the steps, and where they are cut
STEPS = [('down', n) for n in LEVELS] + [('up', n) for n in LEVELS[-2::-1]]
CUTS = [int(c) for c in os.environ.get('CNN_CUTS', '0,3,12,13').split(',')]
class Piece(nn.Module):
    def __init__(s, m, g, a, b):
        super().__init__()
        s.m, s.g, s.a, s.b = m, g, a, b
        made, used = lambda r: [n for k, n in r if k == 'down' and n != 'd5'], lambda r: [n for k, n in r if k == 'up']
        s.needs = [n for n in made(STEPS[:a]) if n in used(STEPS[a:b])]
        s.keeps = [n for n in made(STEPS[a:b]) if n in used(STEPS[b:])]
        s.register_buffer('fixed', features(g, 2., -1.))
        s.register_buffer('spread', SPREAD)
    def sized(s, x, n):
        h = s.g['full_height'] if n == 'full' else s.g['levels'][int(n[1])]['height']
        return x if x.shape[-1] == h else F.interpolate(x, size=(h, h), mode='bilinear', align_corners=False)
    def forward(s, x, *kept):
        m, kept = s.m, dict(zip(s.needs, [v.float() for v in kept]))
        x = x.float()
        if s.a == 0: x = m.stem(((start(x) / 255 - .5) * .125 @ s.spread + s.fixed).permute(2, 0, 1)[None])
        for kind, n in STEPS[s.a:s.b]:
            x = s.sized(x, n)
            if kind == 'up': x = m.merge[n](torch.cat([x, kept[n]], 1))
            elif n != 'full': x = m.enc_proj[n](x)
            for b in (m.enc if kind == 'down' else m.dec)[n]: x = b(x)
            if kind == 'down': kept[n] = x
        if s.b == len(STEPS):
            x = finish(m.head(F.silu(m.head_norm(x)))[0, :3].permute(1, 2, 0) * .25)
        return (x.half(), *[kept[n].half() for n in s.keeps])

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
def prepare(name, raw):
    t = time.time()
    session(raw, f'{OUT}\\{name}.onnx')
    made, t = time.time() - t, time.time()
    if X1: print(f'{name}: prepared for X1 in {made:.0f} s, {os.path.getsize(f"{OUT}/{name}.onnx") / 1e6:.0f} MB', flush=True); return None
    s = session(f'{OUT}\\{name}.onnx')
    print(f'{name}: prepared in {made:.0f} s, loads in {time.time() - t:.1f} s, {os.path.getsize(f"{OUT}/{name}.onnx") / 1e6:.0f} MB', end='', flush=True)
    return s
def timed(s, feeds):
    t = []
    for _ in range(30):
        a = time.perf_counter()
        r = s.run(None, feeds)
        t.append((time.perf_counter() - a) * 1000)
    print(f', {np.median(t):.1f} ms', flush=True)
    return r

os.makedirs(OUT, exist_ok=True)
raw = os.path.join(OUT, 'raw.onnx')
# the finder: 640x384, bytes in, and its twelve answers as they are
m = onnx.load(YUNET)
class Finder: pass
from onnx import helper, TensorProto, numpy_helper
first = m.graph.input[0].name
for d, v in zip(m.graph.input[0].type.tensor_type.shape.dim, (1, 3, FIND_H, FIND_W)): d.dim_value = v
for i in m.graph.initializer:               # the sizes that are written into the reshapes follow from the number of cells
    if i.data_type == TensorProto.INT64 and i.name in {n.input[1] for n in m.graph.node if n.op_type == 'Reshape'}:
        a = numpy_helper.to_array(i).copy()
        if 6400 in a or 1600 in a or 400 in a: a[(a == 6400) | (a == 1600) | (a == 400)] = -1
        i.CopyFrom(numpy_helper.from_array(a, i.name))
for o in m.graph.output: del o.type.tensor_type.shape.dim[:]
m.graph.input[0].type.tensor_type.elem_type = TensorProto.UINT8
m.graph.input[0].name = 'picture'
for d, v in zip(m.graph.input[0].type.tensor_type.shape.dim, (1, FIND_H, FIND_W, 3)): d.dim_value = v
m.graph.node.insert(0, helper.make_node('Transpose', ['picture_float'], [first], perm=[0, 3, 1, 2]))
m.graph.node.insert(0, helper.make_node('Cast', ['picture'], ['picture_float'], to=TensorProto.FLOAT))
del m.graph.value_info[:]                   # the old sizes
m = onnx.shape_inference.infer_shapes(m)
onnx.save(m, raw)
picture = np.zeros((1, FIND_H, FIND_W, 3), np.uint8)
face = np.full((CROP, CROP, 3), 128, np.uint8)
if PICTURE != '-':
    from PIL import Image
    p = Image.open(PICTURE).convert('RGB')
    picture[0, :FIND_W * p.height // p.width] = np.asarray(p.resize((FIND_W, FIND_W * p.height // p.width)))[..., ::-1]
    face = np.asarray(p.resize((CROP, CROP)))
ONLY = os.environ.get('ONLY', 'find,cnn').split(',')
if 'find' in ONLY: s = prepare('find', raw)
if 'find' in ONLY and not X1:
    got = timed(s, {'picture': picture})
    want = ort.InferenceSession(raw, providers=['CPUExecutionProvider']).run(None, {'picture': picture})
    print('   outputs', [(o.name, a.shape) for o, a in zip(s.get_outputs(), got)], 'biggest difference in the scores', max(float(np.abs(a - b).max()) for a, b, o in zip(got, want, s.get_outputs()) if o.name[:3] in ('cls', 'obj')))

g, tag, x0 = geometry(SIZE), '' if SIZE == CROP else f'_{SIZE}', torch.from_numpy(face.copy())
if 'cnn' in ONLY:
    network, _ = load_student_package(CNN, 320, 320, 'cpu')
    network.g = g
    small = (start(x0.float()).numpy() / 255).astype(np.float32)
    with torch.no_grad(): plain = network(torch.from_numpy(build_features(small, g, 12345, 2., 1., 1., -1., True)))
    true = finish(torch.from_numpy(plain.float().numpy().reshape(SIZE, SIZE, 4)[..., :3] / 4))      # as YaNR computes it
    name, pieces = 'cnn', [Piece(for_npu(network), g, a, b).eval() for a, b in zip(CUTS, CUTS[1:])]
    true = true.numpy()
    x, real, kept, real_kept = x0, None, {}, {}
    for i, p in enumerate(pieces):
        feeds = (x, *[kept[n] for n in p.needs])
        with torch.no_grad(): r = p(*feeds)
        torch.onnx.export(p, feeds, raw, input_names=['x'] + [f'in_{n}' for n in p.needs], output_names=['y'] + [f'out_{n}' for n in p.keeps], opset_version=17, dynamo=False)
        s = prepare(f'{name}{tag}_{i}', raw)
        if X1:
            x = r[0]
            kept.update(zip(p.keeps, r[1:]))
            continue
        n = timed(s, {'x': x0.numpy() if real is None else real, **{f'in_{k}': real_kept[k] for k in p.needs}})
        x, real = r[0], n[0]
        kept.update(zip(p.keeps, r[1:]))
        real_kept.update(zip(p.keeps, n[1:]))
    c = lambda v: float(np.abs(v).mean() * 255)
    print(f'{name}{tag}: the change {c(true):.1f} of 255; mine differs {c(x.float().numpy() - true):.2f}', end='' if real is not None else '\n')
    if real is not None: print(f', the NPU {c(real.astype(np.float32) - true):.2f}')
os.remove(raw)
