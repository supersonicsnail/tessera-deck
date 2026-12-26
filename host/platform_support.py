"""Whether this is Windows: the one place that reads `sys.platform`.

Tessera is a Windows program. What depends on Windows is in `platform_windows`, and shared modules get it with
`load('name')`. That package also loads on a machine that is not Windows, where it does nothing: the virtual panel's
tests and the T3 bridge (docker/t3-bridge) use shared modules there.

A Linux host existed until December 2026. It is kept on the branch `archive/linux-support`.
"""
import importlib
import sys

IS_WINDOWS = sys.platform == 'win32'


def load(module: str):
    """The module of `platform_windows` with this name, imported when it is first needed."""
    return importlib.import_module(f'platform_windows.{module}')
