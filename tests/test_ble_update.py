"""Offline only. A native virtual peer in CI, plus the complete two-processor simulator with stock fixtures."""

import hashlib
import struct
import subprocess
import unittest

import pytest
import test_sim_device_uninstall as U
import test_sim_stock_writer as W
import test_simulator as T
import xyf_hosttest
from conftest import verified_build

from xy_forever import usb_proto as P
from xyf_dev import sim
from xyf_dev.host import xyf_host


@pytest.mark.gate
def test_bluetooth_protocol_and_sampled_cuts():
    """Protocol and journal faults, reduced cut matrix. scripts/dev/ble_sweep.py runs the whole set."""
    report = subprocess.run([xyf_hosttest.program('ble_cuts')], capture_output=True, text=True, timeout=24)
    assert report.returncode == 0, report.stdout + report.stderr
    assert 'Bluetooth model passed' in report.stdout


class Board(T.Driver):
    otp = None
    setUpClass = classmethod(T.SimulatorTest.setUpClass.__func__)
    tearDownClass = classmethod(T.SimulatorTest.tearDownClass.__func__)
    tearDown = T.SimulatorTest.tearDown
    connect = T.SimulatorTest.connect

    def setUp(self):
        T.SimulatorTest.setUp(self, otp=self.otp)
        self.journal = self.dir / 'bootpart.bin.ble-job'
        self.chip = self.dir / 'bootpart.bin.ble-chip'
        self.sim.advance(2500)

    def command(self, cmd):
        self.assertTrue(self.sim.control(cmd)['ok'])
        self.sim.advance(4500)
        return self.sim.control('ble status')


@pytest.mark.gate
@unittest.skipIf(T.UNAVAILABLE, T.UNAVAILABLE)
class BluetoothTest(Board, unittest.TestCase):
    def test_probe_and_power_gate(self):
        probe = self.command('ble probe')
        self.assertEqual((probe['result'], probe['prepares'], probe['exits'], probe['marker']), (1, 0, 2, 0))
        self.assertFalse(self.journal.exists())
        self.assertFalse(self.chip.exists())
        self.sim.control('battery none')
        refused = self.command('ble update')
        self.assertEqual((refused['result'], refused['prepares'], refused['exits']), (6, 0, 0))
        self.assertFalse(self.journal.exists())
        self.assertEqual(self.sim.status()['boot_writes'], 0)

    def test_official_requires_the_pinned_application(self):
        source = self.dir / 'bootpart.bin.ble-input'
        for payload in [b'', bytes(244815), bytes(244816), bytes(244817)]:
            source.write_bytes(payload)
            result = self.command('ble official')
            self.assertEqual((result['result'], result['prepares'], result['exits']), (4, 0, 0))
            self.assertFalse(self.journal.exists())

    def test_cut_at_publish_erase_middle_commit_and_release(self):
        for cut in [-1, -3, -5, 494, -10, -11, -12, -13, -14, -15, -16, -17, -18]:
            with self.subTest(cut=cut):
                self.journal.unlink(missing_ok=True)
                self.chip.unlink(missing_ok=True)
                before = self.sim.status()['cuts']
                self.sim.set('ble_cut', cut)
                result = self.command('ble update')
                self.assertEqual(self.sim.status()['cuts'], before + 1)
                self.assertEqual(result['marker'], 0)
                if cut == -1:
                    self.assertFalse(self.journal.exists())
                    self.assertEqual(self.chip.read_bytes()[8], 1)
                    continue
                self.assertEqual(self.chip.read_bytes()[8], 2)
                self.assertEqual(len(self.journal.read_bytes()), 64)
                self.assertEqual(result['prepares'], int(cut in (-3, -5, 494, -10, -11, -12)))
                self.assertEqual(result['result'], 0 if cut in (-17, -18) else 2)
        self.assertEqual(self.sim.status()['boot_writes'], 0)
        self.command('power plain')
        self.assertEqual(self.sim.status()['b'], 'os')

    def test_lost_ack_retry_cap_and_boot_interlock(self):
        self.sim.set('ble_fault', 8)  # accepted chunk 494, lost ACK
        for n, cmd in enumerate(['ble update', 'power plain', 'power fast'], 1):
            result = self.command(cmd)
            self.assertEqual((result['result'], result['marker'], result['exits']), (8, 0xAB0D, 0))
            self.assertEqual(self.journal.read_bytes()[6], n)
            self.assertEqual(self.chip.read_bytes()[:16], b'\xff' * 16)
            self.assertTrue(self.sim.status()['listening'])
        self.sim.set('ble_fault', 0)
        result = self.command('power plain')
        self.assertEqual((result['result'], result['prepares'], result['exits']), (5, 0, 0))
        stored = self.journal.read_bytes()
        self.assertIn('Finishing Bluetooth update...', (self.dir / 'log.txt').read_text())
        self.assertIn('Bluetooth recovery stopped', (self.dir / 'log.txt').read_text())
        dev = self.connect(startup_ready=True)
        for kind, payload in [(P.CONTINUE, b''), (P.ids.LIBRARY_BOOT, b'opxy-121\0'), (P.REBOOT, struct.pack('<I', 1))]:
            self.assertEqual(dev.call(kind, payload)[0], P.ids.S_REFUSED)
        for down in (1, 0):
            self.sim.control(f'realkey {xyf_host.KEYS["m4"]} {down}')
            self.sim.advance(200)
        self.sim.advance(5000)
        self.assertTrue(self.sim.status()['listening'])
        self.assertEqual(self.journal.read_bytes(), stored)
        self.assertEqual(self.sim.status()['boot_writes'], 0)

    def test_restart_with_corrupt_or_missing_job(self):
        self.sim.set('ble_fault', 7)  # lost prepare ACK
        self.assertEqual(self.command('ble update')['exits'], 0)
        stored = self.journal.read_bytes()
        self.sim.stop()
        self.sim = sim.Simulator(
            self.dir / 'yaffs2', self.dir / 'bootpart.bin', binary=self.out, log=self.dir / 'second.log', play=False
        ).start()
        self.sim.advance(5000)
        self.assertEqual(self.sim.status()['b'], 'os')
        self.assertEqual(self.sim.control('ble status')['result'], 2)
        for broken in (stored[:32], stored[:64], stored[:-1] + bytes([stored[-1] ^ 1]), None):
            if broken is None:
                self.journal.unlink()
            else:
                self.journal.write_bytes(broken)
            result = self.command('power plain')
            self.assertIn(result['result'], (3, 4))
            self.assertEqual((result['prepares'], result['exits']), (0, 0))
            self.assertTrue(self.sim.status()['listening'])

    def test_repeated_cut_spends_the_retry_before_prepare(self):
        self.sim.set('ble_fault', 8)
        self.assertEqual(self.command('ble update')['result'], 8)
        # Interrupt the first recovery too. The simulator's automatic restart now gets
        # only the final try, which again loses its chunk acknowledgement.
        self.sim.set('ble_cut', 1)
        self.assertEqual(self.command('power plain')['result'], 8)
        self.assertEqual(self.sim.status()['cuts'], 1)
        self.assertEqual(self.journal.read_bytes()[6], 3)
        self.sim.set('ble_fault', 0)
        self.assertEqual(self.command('power plain')['result'], 5)
        self.assertTrue(self.sim.status()['listening'])

    def test_runtime_proof_is_required_but_does_not_erase_again(self):
        self.sim.set('ble_fault', 15)  # no application greeting
        result = self.command('ble update')
        self.assertEqual((result['result'], result['marker']), (9, 0xAB0D))
        # Installed and still pending. Even an explicit new request cannot replace it.
        saved = self.journal.read_bytes()
        self.assertEqual((saved[5], saved[6], len(saved)), (2, 1, 64 + 244816))
        self.assertEqual(self.command('ble update')['result'], 10)
        self.assertEqual(self.journal.read_bytes(), saved)
        self.sim.set('ble_fault', 0)
        verified = self.command('power plain')
        self.assertEqual((verified['result'], verified['prepares'], verified['marker']), (2, 0, 0))
        self.assertEqual(self.sim.status()['b'], 'os')
        # The simulation can independently check a corrupted flash image against the pin.
        corrupted = bytearray(self.chip.read_bytes())
        corrupted[20] ^= 1
        self.chip.write_bytes(corrupted)
        self.assertEqual(self.command('power plain')['result'], 4)
        self.assertTrue(self.sim.status()['listening'])

    def test_only_a_power_cycle_ends_the_session_and_waiting_for_it_costs_no_try(self):
        self.sim.set('ble_fault', 8)
        self.assertEqual(self.command('ble update')['result'], 8)
        self.sim.set('ble_fault', 0)
        saved, chip = self.journal.read_bytes(), self.chip.read_bytes()
        for _ in range(4):  # more than the tries there are
            boots = self.sim.status()['b_boots']
            for cpu in 'ab':
                self.assertTrue(self.sim.control(f'reset {cpu}')['ok'])
            self.sim.advance(4500)
            self.assertEqual(self.sim.status()['b_boots'], boots + 1)
            result = self.sim.control('ble status')
            self.assertEqual((result['result'], result['prepares'], result['exits']), (11, 0, 0))
            self.assertEqual((self.journal.read_bytes(), self.chip.read_bytes()), (saved, chip))
            self.assertTrue(self.sim.status()['listening'])
        self.assertIn('Bluetooth: turn the OP-XY off and on', (self.dir / 'log.txt').read_text())
        result = self.command('power plain')
        self.assertEqual((result['result'], result['prepares']), (2, 1))
        self.assertEqual(self.sim.status()['b'], 'os')

    def test_an_application_the_last_try_installed_is_started_whatever_the_limit_says(self):
        for n, (fault, cmd) in enumerate([(8, 'ble update'), (8, 'power plain'), (15, 'power plain')], 1):
            self.sim.set('ble_fault', fault)
            self.assertEqual(self.command(cmd)['result'], 8 if fault == 8 else 9)
            self.assertEqual(self.journal.read_bytes()[5:7], bytes((1 if fault == 8 else 2, n)))
        saved = self.journal.read_bytes()
        result = self.command('power plain')  # its greeting missed again: one start of it, no try
        self.assertEqual((result['result'], result['prepares'], result['exits']), (9, 0, 1))
        self.assertEqual(self.journal.read_bytes(), saved)
        self.sim.set('ble_fault', 0)
        result = self.command('power plain')
        self.assertEqual((result['result'], result['prepares'], result['exits']), (2, 0, 1))
        self.assertEqual(self.sim.status()['b'], 'os')


@pytest.mark.gate
@unittest.skipIf(U.UNAVAILABLE, U.UNAVAILABLE)
class BlockedInstallTest(Board, unittest.TestCase):
    """A fixed XY Forever goes in over USB, as the web app and xyf-host install it, and resumes the update."""

    restarted = T.SimulatorTest.restarted
    wait = T.SimulatorTest.wait
    otp = W.OTP

    def test_a_new_build_is_installed_and_resumes_the_job(self):
        data = (verified_build(self) / 'candidate.ldr').read_bytes()
        digest = hashlib.sha256(data).digest()
        self.sim.set('ble_fault', 8)
        self.assertEqual(self.command('ble update')['result'], 8)
        self.sim.set('ble_fault', 0)
        job = self.journal.read_bytes()
        dev = self.connect(startup_ready=True)
        stock = sim.STOCK_OS.read_bytes()
        self.assertEqual(dev.stage(stock), 0)
        self.assertEqual(dev.install(hashlib.sha256(stock).digest())[:2], (P.ids.S_IMAGE, 0))
        self.assertEqual(self.sim.status()['boot_writes'], 0)
        self.assertEqual(dev.stage(data), 0)
        self.assertEqual(dev.install(digest), (0, len(data), 1, len(data) // 512 + 1))
        self.assertEqual(self.sim.control('partition')['sha256'], digest.hex())
        self.assertEqual(dev.call(P.REBOOT, struct.pack('<I', 1))[0], P.ids.S_REFUSED)
        boots = self.sim.status()['b_boots']
        self.assertEqual(dev.call(P.REBOOT, struct.pack('<I', 2))[0], 0)
        dev.t.close()
        self.restarted(boots)
        # The restart left the chip in its session: still blocked, nothing spent, the host served.
        dev = self.connect(startup_ready=True)
        self.assertIn('menu: line: XY Forever installed.', (self.dir / 'log.txt').read_text())
        result = self.sim.control('ble status')
        self.assertEqual((result['result'], result['prepares'], result['exits']), (11, 0, 0))
        self.assertEqual(self.journal.read_bytes(), job)
        self.assertEqual(dev.call(P.CONTINUE)[0], P.ids.S_REFUSED)
        result = self.command('power plain')
        self.assertEqual((result['result'], result['prepares'], result['marker']), (2, 1, 0))
        self.assertEqual(self.sim.status()['b'], 'os')
        self.assertEqual(self.sim.control('partition')['sha256'], digest.hex())


@pytest.mark.gate
@unittest.skipIf(U.UNAVAILABLE, U.UNAVAILABLE)
class BlockedUninstallTest(U.UninstallBase):
    """An unfinished Bluetooth update: no OS is written over XY Forever, whoever asks."""

    otp = U.OTP

    def setUp(self):
        super().setUp()
        self.sim.set('ble_fault', 8)
        self.assertTrue(self.sim.control('ble update')['ok'])
        self.sim.advance(5000)
        self.connect()
        self.sim.settle()
        self.quiet()
        self.assertEqual(self.sim.control('ble status')['result'], 8)
        self.job_file = (self.dir / 'bootpart.bin.ble-job').read_bytes()
        self.before = self.files()

    def kept(self):
        self.sim.advance(5000)
        self.sim.settle()
        self.assertEqual(self.sim.status()['boot_writes'], 0)
        self.assertTrue(self.sim.status()['listening'])
        self.assertEqual(self.files(), self.before)
        self.assertEqual((self.dir / 'bootpart.bin.ble-job').read_bytes(), self.job_file)

    def test_the_uninstall_page_says_why_and_changes_nothing(self):
        self.uninstall_page()
        self.hold_m2()
        self.wait(lambda: self.lines('menu: uninstall: '), 'the answer')
        self.assertEqual(self.lines('menu: uninstall: '), ['Bluetooth write interrupted'])
        self.kept()

    def test_a_computer_is_refused_every_way_to_another_os(self):
        token = self.preview()[3]  # the check alone changes nothing: still answered
        for payload in (struct.pack('<I', 1), struct.pack('<II', 1, token)):
            self.assertEqual(self.dev.call(P.ids.UNINSTALL_START, payload)[0], P.ids.S_REFUSED)
        self.assertEqual(self.dev.call(P.ids.RESTORE_STATUS, struct.pack('<I', 1))[0], 0)
        # An older client's start, which turns the running check into the uninstall.
        self.assertEqual(self.dev.call(P.ids.UNINSTALL_START, struct.pack('<I', 1))[0], P.ids.S_REFUSED)

        def ended():
            code, payload = self.dev.call(P.ids.RESTORE_STATUS, bytes(4))
            return code == 0 and not struct.unpack_from('<I', payload)[0]

        self.wait(ended, 'the check, still only a check')
        self.assertEqual(self.dev.stage(self.image), 0)
        self.assertEqual(self.dev.uninstall(hashlib.sha256(self.image).digest())[:2], (P.ids.S_REFUSED, 0))
        self.kept()
