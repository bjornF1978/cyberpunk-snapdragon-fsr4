# Makes the six networks in models\ again. Only needed if they are to be changed; the finished files are in the project.
#
#   python -I tools\make_models.py <fsr4vk folder> <vela folder> <output folder>
#
# Needs numpy and onnx, and a copy of two other projects, which are not part of this one:
#   https://github.com/dvj5411/fsr4vk        commit 391f62bd   AMD's FSR 4.1.1 files, the network's numbers among them (MIT)
#   https://github.com/zrprod9-cmyk/vela     commit ad90d276   describes the network layer by layer (GPL-3.0)
#
# vela's description is Python code and is run here, so it must be exactly the version that has been read through: other
# files are refused.
#
# This file repeats small pieces of vela's code and changes them, so it is under vela's license: GPL-3.0 (see licenses).
import hashlib
import io
import os
import pickle
import re
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

CHECKED = {
    'gen/gen_n1.py': '352bbbd5d076f742f37dd1c82412c3938fe5033c2a9af234b3e7ec969b3f873b',
    'gen/gen_nf2.py': 'fb68e2c6952a8a48a0a61db3e03425b729d822cffbf8aa9f2a6e5823972e2f9d',
    'gen/performance/gen_nf.py': '09f0c6ccdc9bae4869e1c82e80fb5aeffb82be42652fc7024ebbc8e910c1ae34',
    'gen/ultraperf/gen_nf.py': 'a1d40d387d208847438cd4d3a917e263c2ca8ce949e5363301660bda6b850610',
}
# AMD uses one network for native to performance and another for ultra performance.
PRESETS = {'normal': ('performance', '1080/performance'), 'ultra': ('ultraperf', '2160/ultraperf')}
# vela's graphs are for 1920x1080. For 2560x1440 and 3840x2160 these sizes are replaced in its code, in this order, so that
# a number made by one replacement is never replaced again.
SIZES = {'1080p': ((540, 960), []), '1440p': ((720, 1280), [('540', '720'), ('960', '1280'), ('270', '360'), ('480', '640'), ('135', '180'), ('240', '320')]),
         '2160p': ((1080, 1920), [('540', '1080'), ('960', '1920'), ('270', '540'), ('480', '960'), ('135', '270'), ('240', '480')])}


class NumbersOnly(pickle.Unpickler):
    """Reads a pickle file with plain numbers, and refuses one that could run code."""

    def find_class(self, module, name):
        raise pickle.UnpicklingError(f'not allowed: {module}.{name}')


class SafePickle:
    load = staticmethod(lambda file: NumbersOnly(file).load())


def replace_once(text, old, new):
    assert text.count(old) == 1, old
    return text.replace(old, new)


def read_checked(graphs, name):
    with open(os.path.join(graphs, name), 'rb') as file:
        data = file.read().replace(b'\r\n', b'\n')
    if hashlib.sha256(data).hexdigest() != CHECKED[name]:
        sys.exit(f'{name} is not the version that has been checked')
    return data.decode()


def resize(text, replacements):
    for old, new in replacements:
        text = re.sub(rf'(?<![0-9]){old}(?![0-9])', new, text)
    return text


def load_network(fsr4vk, vela, output, preset, replacements):
    """Runs vela's description. Gives its layers and the functions that build the graph."""
    graphs = os.path.join(vela, 'npu', 'graphs')
    folder, weights = PRESETS[preset]
    parameters = os.path.join(graphs, 'params', folder)
    os.environ['INIT_BIN'] = os.path.join(fsr4vk, 'assets', 'fsr411', 'general', *weights.split('/'), 'initializers.bin')

    # 1: the layers with their numbers
    code = read_checked(graphs, 'gen/gen_n1.py').split('\n# ---------------- layer table')[0]
    code = code.replace('import sys, os, pickle, struct, numpy as np', 'import sys, os, struct, numpy as np').replace("HERE + '/params.pkl'", 'PICKLE')
    if preset == 'ultra':     # as vela's UP2
        old = 'sf=np.full(32, 9), R=np.full(32, 256), lo=16, w4=w4, b4=b4, t_sf=7, t_R=128)'
        code = replace_once(code, old, 'sf=np.full(32, 8), R=np.full(32, 256), lo=16, w4=w4, b4=b4, t_sf=8, t_R=256)')
    first = {'__name__': 'n1', '__file__': __file__, 'pickle': SafePickle, 'PICKLE': os.path.join(parameters, 'params_n1.pkl')}
    arguments, screen = sys.argv, sys.stdout
    sys.argv, sys.stdout = ['n1', output], io.StringIO()
    try:
        exec(compile(code, 'gen_n1', 'exec'), first)
        layers = first['L']
        numbers = np.load(os.path.join(parameters, 'p13_w.npz'))
        layers['p13'] = dict(kind='d', w=numbers['w'].astype(np.int64), b=numbers['b'].astype(np.int64), sh=int(numbers['sh']))
        # AMD has the last block in the step after the network. Here it belongs to the network, so the NPU runs it too.
        numbers = np.load(os.path.join(parameters, 'k1_w.npz'))
        layers['p27'] = {k: numbers[k].astype(np.int64) if numbers[k].ndim else str(numbers[k]) if numbers[k].dtype.kind == 'U' else int(numbers[k]) for k in numbers.files}
        if preset == 'ultra':     # as vela's UP3
            layers['p07']['sh'] = np.load(os.path.join(parameters, 'p07_sh.npy'))

        # 2: the graph's building blocks
        code = resize(read_checked(graphs, f'gen/{folder}/gen_nf.py').split('\nrows = []')[0], replacements)
        code = 'import sys, os, numpy as np\nimport onnx' + code.split('\nimport onnx', 1)[1]
        second = {'__name__': 'nf', 'L': layers, 'OD': output, 'forward_ref': first['forward_ref']}
        exec(compile(code, 'gen_nf', 'exec'), second)
        second['HW']['p27'] = second['HW']['p25']

        # 3: the same with two pixels side by side in one, which is faster on the NPU
        code = resize(read_checked(graphs, 'gen/gen_nf2.py').split('\nVAR = ')[0], replacements)
        code = code.split("exec(compile(src, 'gen_nf_prefix', 'exec'), ns)")[1]
        third = {'__name__': 'nf2', 'ns': second, 'os': os, 'np': np, 'OD': output, 'sys': sys}
        exec(compile(code, 'gen_nf2', 'exec'), third)
    finally:
        sys.argv, sys.stdout = arguments, screen
    return layers, third


def build(layers, vela, name, size):
    """The whole network, in the fast version that rounds a little differently from AMD's."""
    vela['SLICE'], vela['CBCAT'], vela['GRP'] = True, False, False
    graph = vela['NG']('plain', 1)
    block = lambda data, layer: vela['blk2'](graph, layers[layer], data, layer)
    join = lambda data, skip, layer: vela['tail2'](graph, layers[layer], data, skip, layer + 't')

    start = vela['A'](graph.qdq('x', 'xq'), 2, 16, False)
    whole = block(block(start, 'p03'), 'p05')
    half = block(block(block(whole, 'p07'), 'p09'), 'p11')
    quarter = block(block(block(half, 'p13'), 'p15'), 'p17')
    half = block(join(block(quarter, 'p19'), half, 'p19'), 'p21')
    end = block(block(join(block(half, 'p23'), whole, 'p23'), 'p25'), 'p27')

    # bytes in the order the graphics card writes them, 128 = zero
    nodes = [helper.make_node('DequantizeLinear', ['image_in', 'io_s', 'io_z'], ['in_f']), helper.make_node('Transpose', ['in_f'], ['x'], perm=[0, 3, 1, 2])] + graph.nodes + [
        helper.make_node('Transpose', [end.name], ['out_f'], perm=[0, 2, 3, 1]), helper.make_node('QuantizeLinear', ['out_f', 'io_s', 'io_z'], ['image_out'])]
    numbers = graph.inits + [numpy_helper.from_array(np.float32(1), 'io_s'), numpy_helper.from_array(np.uint8(128), 'io_z')]
    shape = [1, size[0], size[1] // 2, 32]
    ends = [[helper.make_tensor_value_info(n, TensorProto.UINT8, shape)] for n in ('image_in', 'image_out')]
    model = helper.make_model(helper.make_graph(nodes, name, *ends, initializer=numbers), opset_imports=[helper.make_opsetid('', 13)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    return model


def main():
    if len(sys.argv) != 4:
        sys.exit('make_models.py <fsr4vk folder> <vela folder> <output folder>')
    fsr4vk, vela, output = map(os.path.abspath, sys.argv[1:])
    os.makedirs(output, exist_ok=True)
    for preset in PRESETS:
        for size_name, (size, replacements) in SIZES.items():
            name = f'{preset}_{size_name}'
            onnx.save(build(*load_network(fsr4vk, vela, output, preset, replacements), name, size), os.path.join(output, name + '.onnx'))
            print(name)


if __name__ == '__main__':
    main()
