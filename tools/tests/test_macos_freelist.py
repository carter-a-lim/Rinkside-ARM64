"""Run after tools/build/macos/build.sh. Exercise the free list without starting the game."""

import json
from pathlib import Path
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / 'out/macos'
GENERATED = ROOT / 'generated/default'


def run():
    # Keep the project's actual headers, target and compiler flags.
    commands = subprocess.check_output([
        'ninja', '-C', BUILD, '-t', 'commands',
        'CMakeFiles/nhllegacy.dir/shared/runtime/freelist_lock.cpp.o',
    ], text=True)
    command = shlex.split(commands.splitlines()[-1])
    flags = command[:command.index('-MD')]
    source = Path(command[command.index('-c') + 1])
    work = Path(tempfile.mkdtemp(dir=ROOT / 'out', prefix='macos-freelist-'))
    print(f'Free-list test in {work}', flush=True)

    # Only these three leaf functions are needed. Preserve their weak entry
    # points so the linker selects the same overrides as in the game.
    units = json.loads((GENERATED / 'codegen.partition.json').read_text())['assignments']
    original = work / 'original.cpp'
    with original.open('w') as out:
        out.write('#include "generated/default/nhllegacy_init.h"\n')
        for address in ('827009A8', '827009C8', '82700A10'):
            unit = GENERATED / f'nhllegacy_recomp.{units[address]}.cpp'
            text = unit.read_text()
            start = text.index(f'DEFINE_REX_FUNC(sub_{address})')
            end = text.index('\n}', start) + 2
            out.write(text[start:end] + '\n')

    # Keep the standalone threads on libc++'s allocator. Pulling in the
    # runtime for logging alone replaces operator new in this executable.
    quiet = work / 'quiet.h'
    quiet.write_text('#include <rex/logging.h>\n#undef REXLOG_INFO\n#define REXLOG_INFO(...) ((void)0)\n')
    test = Path(__file__).with_suffix('.cpp').resolve()
    exe = work / 'freelist'
    subprocess.run([*flags, '-include', quiet, original, source, test, '-Wl,-dead_strip', '-o', exe],
                   cwd=BUILD, check=True)
    with (work / 'result.log').open('w') as log:
        for _ in range(10):
            result = subprocess.run([exe], timeout=15, stdout=subprocess.PIPE, text=True)
            log.write(result.stdout)
            print(result.stdout, end='', flush=True)
            result.check_returncode()


if __name__ == '__main__':
    run()
