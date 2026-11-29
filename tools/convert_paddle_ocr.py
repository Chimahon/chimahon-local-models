"""Convert Kellenok's FP32 ONNX models to Chimahon's FP16 NCNN interface.

Requires pnnx on PATH and an ncnnoptimize executable (NCNN 20260526).
Outputs weights only; never publishes a release.
"""
import argparse
from pathlib import Path
import subprocess

def adapt_interface(path, recognition):
    lines = path.read_text(encoding='utf-8').strip().splitlines()
    layers, blobs = map(int, lines[1].split())
    rows = [line.split() for line in lines[2:]]
    if recognition:
        # Existing libpaddle_ocr.so consumes CTC logits, not probabilities.
        last = rows[-1]
        if last[0] != 'Softmax' or last[2:4] != ['1', '1'] or last[5] != 'out0':
            raise ValueError('Unexpected recognition output; inspect before replacing models')
        output_blob = last[4]
        rows.pop()
        layers -= 1
        blobs -= 1
    else:
        output_blob = 'out0'
    for row in rows:
        if row[0] == 'Input' and row[1] == 'in0':
            row[1] = 'input'
        count = int(row[2]) + int(row[3])
        for i in range(4, 4 + count):
            if row[i] == 'in0':
                row[i] = 'input'
            elif row[i] == output_blob:
                row[i] = 'output'
    path.write_text('7767517\n' + f'{layers} {blobs}\n' + '\n'.join(' '.join(row) for row in rows) + '\n', encoding='utf-8')

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True, help='Directory with det/, rec/ and ppocrv6_dict.txt')
    parser.add_argument('--output', type=Path, required=True, help='Staging output directory')
    parser.add_argument('--ncnnoptimize', type=Path, required=True)
    parser.add_argument('--version', default='', help='Optional upstream filename suffix (e.g. v0.2)')
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    shapes = {'det': ('[1,3,960,960]', '[1,3,480,640]'), 'rec': ('[1,3,48,320]', '[1,3,48,640]')}
    for name, (shape, second_shape) in shapes.items():
        filename = f'manga_{name}_{args.version}.onnx' if args.version else f'manga_{name}.onnx'
        model = args.source / name / filename
        # Two input shapes keep spatial dimensions dynamic.
        subprocess.run(['pnnx', str(model), f'inputshape={shape}', f'inputshape2={second_shape}', 'fp16=1'], check=True)
        param = args.output / f'manga_{name}_fp16.param'
        weights = args.output / f'manga_{name}_fp16.bin'
        subprocess.run([str(args.ncnnoptimize), str(model.with_suffix('.ncnn.param')), str(model.with_suffix('.ncnn.bin')), str(param), str(weights), '65536'], check=True)
        adapt_interface(param, recognition=name == 'rec')
    # Preserve the original bundle's CRLF dictionary encoding.
    dictionary = (args.source / 'ppocrv6_dict.txt').read_text(encoding='utf-8')
    (args.output / 'ppocrv6_dict.txt').write_bytes(dictionary.replace('\r\n', '\n').replace('\n', '\r\n').encode('utf-8'))

if __name__ == '__main__':
    main()
