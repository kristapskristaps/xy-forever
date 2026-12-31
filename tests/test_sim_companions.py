"""The read-only reader, from the host command to both simulated serial links."""

import struct
import unittest

import pytest
import test_simulator as T

from xy_forever import usb_proto as P
from xyf_dev.host import host_probe


@unittest.skipIf(T.UNAVAILABLE, T.UNAVAILABLE)
class CompanionsTest(T.Driver, unittest.TestCase):
    setUpClass = classmethod(T.SimulatorTest.setUpClass.__func__)
    tearDownClass = classmethod(T.SimulatorTest.tearDownClass.__func__)
    setUp, tearDown = T.SimulatorTest.setUp, T.SimulatorTest.tearDown
    connect = T.SimulatorTest.connect

    @pytest.mark.sim
    def test_inventory(self):
        """The real CLI path. UART0 still carries key edges during a query. A split reply, a greeting
        with no reply and a bad CRC all leave UART1 closed. The simulator rejects other transmissions."""
        dev = self.connect(startup_ready=True)

        def call(start=0, version=1):
            return dev.call(P.ids.COMPANIONS_GET, struct.pack('<II', version, start))

        self.assertEqual(call(2)[0], P.ids.S_BAD_REQUEST)
        self.assertEqual(call(1, 2)[0], P.ids.S_UNSUPPORTED)
        self.assertEqual(dev.call(P.ids.COMPANIONS_GET, b'')[0], P.ids.S_BAD_REQUEST)
        self.assertEqual(call(), (0, struct.pack('<14I', 1, *([0] * 13))))
        lines = []
        self.assertEqual(host_probe.companions(dev, lines.append), 0, lines)
        self.assertEqual(
            lines[1:],
            [
                'Backplane: 1.0.7+0 (mode: application, inferred from framed reply)',
                'Bluetooth: 1.0.1+0 (mode: application)',
            ],
        )
        for fault, expected in [(1, (3, 3, 2)), (2, (4, 3, 0)), (0, (2, 2, 1))]:
            self.assertTrue(self.sim.control(f'set companion_fault {fault}').get('ok'))
            before = host_probe.input_log(dev)[0]
            self.assertEqual(call(1)[0], 0)
            for down in (1, 0):
                self.assertTrue(self.sim.control(f'realkey 55 {down}').get('ok'))
            self.sim.advance(200)
            self.assertGreaterEqual(host_probe.input_log(dev)[0], before + 2)
            code, body = call()
            self.assertEqual(code, 0)
            words = struct.unpack('<14I', body)
            self.assertEqual((words[2], words[8], words[9]), expected, words)
        log = (self.dir / 'log.txt').read_text()
        self.assertEqual(log.count('companion info: PSoC'), 4)
        self.assertEqual(log.count('companion info: Nordic'), 4)
        self.assertEqual(log.count('Nordic closed'), 4)
