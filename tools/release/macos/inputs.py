"""Provision a clean, private build on a disposable Apple Silicon runner."""
import hashlib
import os
from pathlib import Path
import re
import shutil
import tempfile
import urllib.request
import zipfile

required = {
    'default.xex', 'metal/converter/include/metal_irconverter.h',
    'metal/dxc/dxc/Support/WinAdapter.h', 'metal/lib/libdxilconv.dylib',
    'metal/converter/lib/libmetalirconverter.dylib',
}

def unpack(package, digest, game, metal):
    sha = hashlib.sha256()
    for chunk in iter(lambda: package.read(1024 * 1024), b''):
        sha.update(chunk)
    if not re.fullmatch('[a-f0-9]{64}', digest) or sha.hexdigest() != digest:
        raise ValueError('Private build input checksum mismatch')
    game.mkdir(parents=True, exist_ok=False)
    metal.mkdir(parents=True, exist_ok=False)
    with zipfile.ZipFile(package) as z:
        if not required.issubset(z.namelist()):
            raise ValueError('Missing build inputs')
        for entry in z.infolist():
            name = entry.filename
            if entry.is_dir():
                continue
            header = re.fullmatch(r'metal/(converter/include|dxc)/[A-Za-z0-9_./+-]+\.(h|hpp|inl)', name)
            # The game's shader files, for the iOS precompiled shader store
            # (tools/build/ios/precompile_shaders.cpp reads the warmup ranges
            # out of them).
            shader = re.fullmatch(r'shaders/[A-Za-z0-9_]+\.fxo', name)
            if '..' in name.split('/') or (name not in required and not header and not shader):
                raise ValueError('Unexpected build input')
            dst = (game / name if name == 'default.xex' or shader
                   else metal / Path(name).relative_to('metal'))
            dst.parent.mkdir(parents=True, exist_ok=True)
            # Create regular files only. Do not restore ZIP symlinks or permissions.
            with z.open(entry) as src, dst.open('xb') as output:
                shutil.copyfileobj(src, output)

class HTTPSOnly(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not newurl.startswith('https://'):
            raise ValueError('Insecure redirect')
        return super().redirect_request(req, fp, code, msg, headers, newurl)

if __name__ == '__main__':
    url = os.environ.pop('MAC_INPUTS_URL')
    if not url.startswith('https://'):
        raise ValueError('Expected a private HTTPS download')
    with tempfile.TemporaryFile() as f:
        try:
            with urllib.request.build_opener(HTTPSOnly()).open(url, timeout=120) as response:
                shutil.copyfileobj(response, f)
        except Exception:
            raise RuntimeError('Private build input download failed') from None
        f.seek(0)
        unpack(f, os.environ['MAC_INPUTS_SHA256'], Path('out/game'), Path(os.environ['METAL_TOOLS']))
