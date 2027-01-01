"""Offline Bluetooth recovery sweep. Uses only a disposable board, never a serial port.

uv run python scripts/dev/ble_sweep.py [--official]
"""

import argparse
import hashlib
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

import xyf_hosttest

from xyf_dev import paths, sim

OFFICIAL = paths.DECRYPTED / 'opxy_firmware_1_2_5/firmware/ble/bin/ble.bin'
SHA256 = '5a713c93a5e5ccd1af4ceb5e21d8cfd2a1f37cf6d9b197da96f70f62234052fe'


def sweep(folder, official, cuts):
    root = folder / 'yaffs2'
    partition = folder / 'bootpart'
    job = folder / 'bootpart.ble-job'
    chip = folder / 'bootpart.ble-chip'
    sim.seed(root)
    if official:
        data = OFFICIAL.read_bytes()
        if hashlib.sha256(data).hexdigest() != SHA256:
            raise ValueError('wrong Bluetooth application')
        (folder / 'bootpart.ble-input').write_bytes(data)
    else:
        data = bytes((i * 37 + (i >> 8)) & 255 for i in range(244816))
    with sim.Simulator(root, partition, log=folder / 'board.log', deadline_s=600) as board:
        board.advance(3000)
        for idx, cut in enumerate(cuts, 1):
            # The board is idle at the menu. Reset only the two simulated persistent objects
            # between independent cases, never between the fault and the recovery.
            job.unlink(missing_ok=True)
            chip.unlink(missing_ok=True)
            board.set('ble_cut', cut)
            if not board.control('ble official' if official else 'ble update')['ok']:
                raise RuntimeError(f'cut {cut}: board not ready')
            board.advance(4000)
            result = board.control('ble status')
            state = board.status()
            if state['cuts'] != idx or not state['listening'] or result['marker'] or state['boot_writes']:
                raise RuntimeError(f'cut {cut}: missing reset, marker or boot write: {state}, {result}')
            if cut in (-1, -2):
                if result['result'] or job.exists() or chip.read_bytes()[8] != 1:
                    raise RuntimeError('write before journal publication')
            elif (
                result['result'] not in (0, 2)
                or job.stat().st_size != 64
                or job.read_bytes()[5] != 3
                or chip.read_bytes()[16 : 16 + len(data)] != data
            ):
                raise RuntimeError(f'cut {cut}: incomplete recovery: {result}')
            if idx % 100 == 0:
                print(f'{idx} board cuts passed', flush=True)
        if not board.control('power plain')['ok']:
            raise RuntimeError('plain power-on refused')
        board.advance(5000)
        if not all(board.status()[cpu] == 'os' for cpu in ('a', 'b')):
            raise RuntimeError('boot still blocked after successful recovery')
    print(f'{len(cuts)} board cuts passed and both processors booted')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--official', action='store_true', help='use the private stock 1.2.5 application')
    args = parser.parse_args()
    tool = [xyf_hosttest.program('ble_cuts'), '--all']
    if args.official:
        tool.append(OFFICIAL)
    subprocess.run(tool, check=True, timeout=300)
    with TemporaryDirectory(prefix='xyf-ble-') as tmp:
        sweep(Path(tmp), args.official, [*range(-1, -25, -1), *range(1, 989)])


if __name__ == '__main__':
    main()
