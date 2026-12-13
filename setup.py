import os
import shutil
import subprocess
import sys
import sysconfig
from pathlib import Path
from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext


class KryptonBuildExt(build_ext):
    def build_extensions(self):
        if sys.platform == "win32" and not self._has_msvc() and shutil.which("g++"):
            for ext in self.extensions:
                self._build_with_mingw(ext)
            return
        for ext in self.extensions:
            if sys.platform == "win32":
                ext.extra_compile_args = ["/std:c++20", "/O2", "/EHsc", "/DNDEBUG"]
                ext.libraries = ["cabinet"]
            else:
                ext.extra_compile_args = ["-std=c++20", "-O2", "-DNDEBUG", "-pthread"]
                ext.extra_link_args = ["-pthread"]
                ext.libraries = ["z"]
        super().build_extensions()

    @staticmethod
    def _has_msvc():
        if shutil.which("cl"):
            return True
        for key in ("VSINSTALLDIR", "VCINSTALLDIR"):
            if os.environ.get(key):
                return True
        return False

    def _build_with_mingw(self, ext):
        ext_path = Path(self.get_ext_fullpath(ext.name))
        ext_path.parent.mkdir(parents=True, exist_ok=True)
        py_include = sysconfig.get_path("include")
        ver = f"{sys.version_info.major}{sys.version_info.minor}"
        py_dll = Path(sys.base_prefix) / f"python{ver}.dll"
        if not py_dll.is_file():
            py_dll = Path(sys.executable).parent / f"python{ver}.dll"
        cmd = [
            "g++",
            "-std=c++20",
            "-O2",
            "-DNDEBUG",
            "-shared",
            "-DMS_WIN64",
            "-I",
            py_include,
            *[str(s) for s in ext.sources],
            str(py_dll),
            "-lcabinet",
            "-static",
            "-o",
            str(ext_path),
        ]
        subprocess.check_call(cmd)


setup(
    ext_modules=[
        Extension(
            "krypton_kv",
            sources=["python/krypton_py.cpp"],
            depends=["krypton.hpp"],
            language="c++",
        )
    ],
    cmdclass={"build_ext": KryptonBuildExt},
)
