"""Marks a test that needs Windows. The others also run on the Linux machines that test the firmware and the page.

    @windows_only                     a test or a class of tests
    windows_only_module(__name__)     a whole file, at the top of it (before the file's other imports)
"""
import sys
import unittest

IS_WINDOWS = sys.platform == 'win32'

windows_only = unittest.skipUnless(IS_WINDOWS, 'Windows only')


def windows_only_module(name):
    if not IS_WINDOWS:
        raise unittest.SkipTest(f'{name} tests Windows behaviour')
