"""Append only public build inputs, with Linux extraction modes even on Windows."""
import io
import pathlib
import sys
import tarfile


# This WSL1 provider needs only its own filesystem and the loopback listener.
# Apply the policy before first boot, without touching the runner's WSL defaults.
WSL_CONFIG = b"""[automount]
enabled=false
mountFsTab=false
[interop]
enabled=false
appendWindowsPath=false
[network]
generateResolvConf=false
"""


def add_inputs(archive, binary, entry, draft):
    inputs = (('d04/provider.test', binary, 0o755), ('d04/linux-entry.sh', entry, 0o755),
              ('d04/review.txt', draft, 0o444))
    for _, source, _ in inputs:
        if source.is_symlink() or not source.is_file():
            raise ValueError('expected a regular first-party build input')
    with tarfile.open(archive, 'a', format=tarfile.PAX_FORMAT) as t:
        for member in t.getmembers():
            name = member.name.removeprefix('./').rstrip('/')
            if name.split('/')[0] == 'd04' or name == 'etc/wsl.conf' or (name == 'etc' and not member.isdir()):
                raise ValueError('unexpected pre-existing fixture data or WSL policy in base image')
        config = tarfile.TarInfo('etc/wsl.conf')
        config.mode, config.size = 0o644, len(WSL_CONFIG)
        t.addfile(config, io.BytesIO(WSL_CONFIG))
        d = tarfile.TarInfo('d04')
        d.type, d.mode = tarfile.DIRTYPE, 0o755
        t.addfile(d)
        for name, path, mode in inputs:
            f = tarfile.TarInfo(name)
            f.mode, f.size = mode, path.stat().st_size
            with path.open('rb') as stream:
                t.addfile(f, stream)


if __name__ == '__main__':
    add_inputs(*(pathlib.Path(arg) for arg in sys.argv[1:]))
