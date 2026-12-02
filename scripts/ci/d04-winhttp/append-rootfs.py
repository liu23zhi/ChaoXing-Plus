"""Append only public build inputs, with Linux extraction modes even on Windows."""
import pathlib
import sys
import tarfile


def add_inputs(archive, binary, entry, draft):
    inputs = (('d04/provider.test', binary, 0o755), ('d04/linux-entry.sh', entry, 0o755),
              ('d04/review.txt', draft, 0o444))
    for _, source, _ in inputs:
        if source.is_symlink() or not source.is_file():
            raise ValueError('expected a regular first-party build input')
    with tarfile.open(archive, 'a', format=tarfile.PAX_FORMAT) as t:
        if any(m.name.lstrip('./').split('/')[0] == 'd04' for m in t.getmembers()):
            raise ValueError('unexpected pre-existing fixture data in base image')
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
