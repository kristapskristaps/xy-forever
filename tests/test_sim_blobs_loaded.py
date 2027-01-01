"""The first new name in blobs/ after a start makes yaffs read the header of every file there (1 s for 2,650). The idle
menu has them read before, a slice at a time (usb_menu_job_slot.cpp blobs_turn, storage_server_blobs.ipp load_blobs).
The simulator counts the headers read (status blob_loads), each once a mount."""

import hashlib
import unittest

import pytest
import test_sim_pack_import as I

from xy_forever.usb_proto import ids
from xyf_dev.host import xyf_host

FILES = 120
SHIFT = xyf_host.KEYS['shift']


@pytest.mark.sim
@unittest.skipIf(I.UNAVAILABLE, I.UNAVAILABLE)
class BlobsLoaded(I.PackSetup):
    def seeded(self):
        blobs = self.root / 'xy-forever/blobs'
        pack = self.root / 'content/ours'
        for folder in blobs, pack:
            folder.mkdir(parents=True, exist_ok=True)
        for i in range(FILES):
            blob = blobs / hashlib.sha256(b'ours %d' % i).hexdigest()
            blob.write_bytes(b'x')
            if i % 4 == 0:  # some are links to a pack's files
                (pack / str(i)).hardlink_to(blob)
        self.files = len(list(blobs.iterdir()))

    def loads(self):
        return self.sim.status()['blob_loads']

    def tap(self, k):
        self.assertTrue(self.sim.control(f'realkey {SHIFT} {k}').get('ok'))

    def start_over(self):
        """A new start that only `advance` moves on (a slow host would find every header read); the headers read before."""
        self.sim.set('hold_clock', 1)
        self.sim.control('power play')
        return self.loads()

    def turn_on(self):
        """test.tfw turned on, a key kept in use meanwhile, then imported by SHIFT + m4 (the menu stays); the headers read
        when that began."""
        read = lambda: len(self.lines('menu: the library read again'))
        seen = read()
        self.assertEqual(self.held(lambda: self.change('enable', 'test.tfw')), ids.S_OK)
        # (the save's window closed too: the library read again then takes back a key of the same pass)
        saved = lambda: (self.tap(1), self.tap(0), self.saved() == ('test.tfw', None) and read() > seen)[2]
        self.sim.until(saved, 'the save', most=100)
        before = self.loads()
        for name, pressed in ('shift', 1), ('m4', 1), ('m4', 0), ('shift', 0):
            self.assertTrue(self.sim.control(f'realkey {xyf_host.KEYS[name]} {pressed}').get('ok'))
        self.sim.set('hold_clock', 0)
        self.sim.until(self.live.exists, 'the import', most=100)
        self.sim.settle()
        return before

    def test_the_idle_menu_reads_them_once_and_gives_way(self):
        """Kept: the first import after a start no longer waits for every stored file's header."""
        before = self.start_over()
        self.sim.until(lambda: self.loads() > before, 'the first slice', most=20)
        every = before + self.files
        self.assertLess(self.loads(), every)  # not all at once
        self.tap(1)  # a key comes first, for half a second
        self.tap(0)
        self.sim.advance(20)
        held = self.loads()
        self.sim.advance(300)
        self.assertEqual(self.loads(), held)
        self.assertLess(held, every)
        self.sim.advance(3000)  # long before the idle cleanup, which looks at every name too
        self.assertEqual(self.loads(), every)  # on from there: none twice
        self.reconnect()
        self.turn_on()
        self.assertEqual(self.loads(), every)  # the import's new names read none
        self.assertEqual(self.dev.change(ids.DELETE_FILE, '/yaffs2/xy-forever/log/menu.txt')[0], ids.S_OK)
        self.sim.advance(20000)
        self.assertEqual(self.loads(), every)

    def test_an_import_right_after_the_start_comes_first(self):
        every = self.start_over() + self.files
        self.reconnect()
        self.assertLess(self.turn_on(), every)
        self.assertEqual(self.loads(), every)


if __name__ == '__main__':
    unittest.main()
