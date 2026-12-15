"""Compile coverage only. Read JSON artifacts without installing or running packages."""
import base64, hashlib, io, json, re, subprocess, sys, tarfile
from pathlib import Path

target = Path(sys.argv[1])
seen = set()
for line in Path(__file__).with_name('packages.txt').read_text().splitlines():
    name, version, integrity = line.split()
    slug = name.split('/')[-1]
    data = subprocess.check_output(['curl','-fsSL','--max-time','90',
        f'https://registry.npmjs.org/{name}/-/{slug}-{version}.tgz'])
    if 'sha512-' + base64.b64encode(hashlib.sha512(data).digest()).decode() != integrity:
        raise ValueError(name)
    start = len(seen)
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as tar:
        for item in tar:
            if not item.isfile() or not item.name.endswith('.json') or item.size > 5000000:
                continue
            obj = json.load(tar.extractfile(item))
            if not isinstance(obj, dict):
                continue
            code = obj.get('deployedBytecode')
            if isinstance(code,dict):
                code = code.get('object')
            if not isinstance(code,str):
                continue
            code = code.removeprefix('0x').lower()
            if not re.fullmatch('[0-9a-f]{200,49152}',code) or len(code)%2 or code in seen:
                continue
            seen.add(code)
            label = re.sub('[^A-Za-z0-9_-]', '_', Path(item.name).stem)
            (target / f'pkg-{slug}-{len(seen)}-{label}').write_text(code)
    print(name,len(seen)-start)
