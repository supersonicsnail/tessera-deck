"""HWiNFO's shared memory and AMD's driver library on Windows, each played by a stand-in that fills the same structures."""
import ctypes
import mmap
import os
import struct
import unittest
from unittest.mock import Mock, patch

import repo  # noqa: F401
from platform_marks import windows_only
from platform_windows import gpu_adl, hwinfo


def hwinfo_block(sensors, readings, magic=b'HWiS', sensor_size=264, reading_size=316):
    """The table as HWiNFO documents it. A sensor is (original, user) name; a reading (kind, sensor, id, original, user, unit, value)."""
    names = b''.join(struct.pack('<II128s128s', 0, 0, original, user) for original, user in sensors)
    rows = b''.join(struct.pack('<III128s128s16sdddd', kind, sensor, number, original, user, unit, value, value - 1, value + 1, value)
                    for kind, sensor, number, original, user, unit, value in readings)
    header = struct.pack('<4sIIqIIIIIII', magic, 1, 0, 0, 48, sensor_size, len(sensors), 48 + len(names), reading_size, len(readings), 0)
    return header.ljust(48, b'\0') + names + rows


def readings_of(block):
    memory = ctypes.create_string_buffer(block, len(block))
    return hwinfo.HWiNFOReader._readings(ctypes.addressof(memory))


SENSORS = [(b'CPU [#0]: Ryzen', b''), (b'GPU [#0]: Radeon', b'My card')]
READINGS = [(1, 0, 7, b'CPU (Tctl/Tdie)', b'', '°C'.encode('cp1252'), 61.5), (3, 1, 9, b'GPU Fan', b'Fan', b'RPM', 1200.0),
            (1, 99, 1, b'Lost', b'', b'', 1.0)]


class HwinfoTests(unittest.TestCase):
    def test_the_table_is_read_and_the_users_own_names_win(self):
        cpu, fan, lost = readings_of(hwinfo_block(SENSORS, READINGS))
        self.assertEqual(cpu, {'type': 1, 'sensor': 'CPU [#0]: Ryzen', 'id': 7, 'label': 'CPU (Tctl/Tdie)', 'unit': '°C',
                               'value': 61.5, 'min': 60.5, 'max': 62.5, 'avg': 61.5})
        self.assertEqual((fan['sensor'], fan['label'], fan['unit'], fan['value']), ('My card', 'Fan', 'RPM', 1200.0))
        self.assertEqual(lost['sensor'], '', 'a reading of a sensor that is not there')

    def test_a_table_that_makes_no_sense_gives_nothing(self):
        self.assertEqual(readings_of(hwinfo_block(SENSORS, READINGS, magic=b'DEAD')), [])  # HWiNFO marks a closed table so
        self.assertEqual(readings_of(hwinfo_block(SENSORS, READINGS, sensor_size=8)), [])
        self.assertEqual(readings_of(hwinfo_block(SENSORS, READINGS, reading_size=5000)), [])
        header = struct.pack('<4sIIqIIIIIII', b'HWiS', 1, 0, 0, 48, 264, 0, 48, 4096, 65536, 0)  # 256 MB of readings
        self.assertEqual(readings_of(header.ljust(48, b'\0')), [])

    @windows_only
    def test_it_is_found_by_its_name_and_missing_when_hwinfo_is_closed(self):
        block = hwinfo_block(SENSORS, READINGS)
        reader = hwinfo.HWiNFOReader()
        with patch.object(hwinfo.HWiNFOReader, 'MAP_NAME', f'Local\\TesseraTest{os.getpid()}'):
            self.assertEqual(reader.read(), [])
            with mmap.mmap(-1, len(block), tagname=reader.MAP_NAME) as shared:
                shared.write(block)
                self.assertEqual([item['label'] for item in reader.read()], ['CPU (Tctl/Tdie)', 'Fan', 'Lost'])


class FakeAdl:
    """atiadlxx.dll with two cards: the processor's own (two outputs on bus 1) and one with a fan (bus 3)."""
    OUTPUTS = [(0, 1), (1, 1), (4, 3)]  # adapter index, bus
    SLOTS = {0: {8: 40, 23: 25}, 4: {8: 47, 14: 900, 23: 180, 19: 62}}

    def __init__(self, starts=0):
        self.starts, self.created, self.asked = starts, 0, []

    def ADL2_Main_Control_Create(self, malloc, connected, context):
        self.created += 1
        assert malloc(64)  # the driver takes its memory from us
        return self.starts

    def ADL2_Adapter_NumberOfAdapters_Get(self, context, count):
        count._obj.value = len(self.OUTPUTS)
        return 0

    def ADL2_Adapter_AdapterInfo_Get(self, context, infos, size):
        assert size == ctypes.sizeof(infos)
        for info, (index, bus) in zip(infos, self.OUTPUTS, strict=True):
            info.iAdapterIndex, info.iBusNumber = index, bus
        return 0

    def ADL2_New_QueryPMLogData_Get(self, context, index, block):
        self.asked.append(index)
        if index not in self.SLOTS:
            return -1
        for slot, value in self.SLOTS[index].items():
            block._obj.sensors[slot].supported, block._obj.sensors[slot].value = 1, value
        return 0


class AdlTests(unittest.TestCase):
    def reader(self, library):
        load = patch.object(ctypes, 'WinDLL', create=True, **({'side_effect': library} if isinstance(library, Exception) else {'return_value': library}))
        self.load = self.enterContext(load)
        self.enterContext(patch.object(ctypes, 'WINFUNCTYPE', ctypes.CFUNCTYPE, create=True))
        reader = gpu_adl.AdlReader()
        reader._failed = False  # as on Windows
        return reader

    def test_the_card_with_a_fan_is_found_once_and_read_each_time(self):
        library = FakeAdl()
        reader = self.reader(library)
        wanted = {'gpu_temp': 47.0, 'gpu_power': 180.0, 'gpu_fan': 900.0, 'gpu_load': 62.0}
        self.assertEqual(reader.sample(), wanted)
        self.assertEqual(library.asked, [0, 4, 4], 'one look per card, not per output')
        self.assertEqual(reader.sample(), wanted)
        self.assertEqual(library.asked[3:], [4])
        self.assertEqual(library.created, 1)

    def test_a_pc_without_the_driver_is_asked_once(self):
        reader = self.reader(OSError('atiadlxx.dll not found'))
        self.assertEqual((reader.sample(), reader.sample()), ({}, {}))
        self.assertEqual(self.load.call_count, 1)

    def test_a_driver_that_does_not_start_gives_nothing(self):
        self.assertEqual(self.reader(FakeAdl(starts=-1)).sample(), {})

    def test_no_card_with_readings_gives_nothing(self):
        library = FakeAdl()
        with patch.object(library, 'SLOTS', {}, create=True):
            self.assertEqual(self.reader(library).sample(), {})

    def test_a_driver_that_fails_later_is_left_alone(self):
        library = FakeAdl()
        reader = self.reader(library)
        self.assertTrue(reader.sample())
        library.ADL2_New_QueryPMLogData_Get = Mock(side_effect=OSError('access violation'))
        self.assertEqual(reader.sample(), {})
        self.assertEqual((reader.sample(), self.load.call_count), ({}, 1))


if __name__ == '__main__':
    unittest.main()
