"""Compile and run the read-only MMU code-bank readiness check with mocked bindings."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]


class Z8CodeReadyTests(unittest.TestCase):
    def test_compiled_code_ready_predicate(self):
        compiler=shutil.which('clang') or shutil.which('gcc')
        if not compiler:
            candidate=Path('C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/Llvm/x64/bin/clang.exe')
            if candidate.is_file():compiler=str(candidate)
        if not compiler:raise RuntimeError('Clang or GCC required for compiled code-ready fixture')
        with tempfile.TemporaryDirectory(prefix='fenestra-z8-code-ready-') as directory:
            headers=Path(directory)
            (headers/'z8_full_bindings.h').write_text(
                '#ifndef FX_Z8_FULL_BINDINGS_H\n#define FX_Z8_FULL_BINDINGS_H\n'
                '#define FX_Z8_UI_LANGUAGES 1u\n'
                '#define FX_Z8_UI_TEXT_BASE 100u\n'
                '#define FX_Z8_ADDR_43014bb8 0x1000u\n'
                '#define FX_Z8_ADDR_40d30458 0x1000u\n'
                '#define FX_Z8_ADDR_40d30498 0x1000u\n'
                '#define FX_Z8_ADDR_a02822824 0x1000u\n'
                '#define FX_Z8_ADDR_a02f4ab30 0x1000u\n'
                '#define FX_Z8_ADDR_a02f4ab40 0x1000u\n'
                '#define FX_Z8_ADDR_a02f4ab38 0x1000u\n'
                '#define FX_Z8_ADDR_a02f4ab28 0x1000u\n'
                '#define FX_Z8_ADDR_403d6908 0x1000u\n'
                '#define FX_Z8_ADDR_403d69d4 0x1000u\n'
                '#define FX_Z8_ADDR_402dc960 0x1000u\n'
                '#define FX_Z8_ADDR_402dc9c0 0x1000u\n'
                '#endif\n')
            (headers/'z8_native_arena_profile.h').write_text(
                '#ifndef FX_Z8_NATIVE_ARENA_PROFILE_H\n#define FX_Z8_NATIVE_ARENA_PROFILE_H\n'
                '#include <stdint.h>\n'
                'typedef struct {uint64_t address;uint32_t bytes,flags;} FxZ8NativeResourceRoot;\n'
                '#define FX_Z8_NATIVE_ARENA_DEPENDENCY UINT64_C(0)\n'
                '#define FX_Z8_NATIVE_ARENA_PROFILE_IDENTITY {0}\n'
                '#define FX_Z8_NATIVE_RESOURCE_ROOT_COUNT 1u\n'
                '#define FX_Z8_NATIVE_RESOURCE_ROOT_INITIALIZER {{0u,8u,8u}}\n'
                '#endif\n')
            output=headers/('code_ready.exe' if os.name=='nt' else 'code_ready')
            command=[compiler,'-std=c11','-O1','-Wall','-Wextra','-Werror','-Wconversion','-Wshadow',
                '-I'+str(headers),'-I'+str(ROOT/'include'),'-I'+str(ROOT/'src/platform/z8_c311_full'),
                str(ROOT/'tests/test_z8_code_ready.c'),
                str(ROOT/'src/platform/z8_c311_full/native_capsules.c'),
                str(ROOT/'src/sha256.c'),str(ROOT/'src/memory.c'),'-o',str(output)]
            built=subprocess.run(command,capture_output=True,text=True,timeout=45)
            self.assertEqual(built.returncode,0,built.stdout+built.stderr)
            result=subprocess.run([str(output)],check=True,capture_output=True,text=True,timeout=10)
            self.assertIn('PASS: MMU code-bank readiness predicate',result.stdout)


if __name__=='__main__':unittest.main()