"""Build the Daytona USA (Revision A) port: recompile the i960, TGP and 68000 programs from roms/ and link.

usage: python tools/build.py [boot|game|all]     (default all)
  boot -> work/daytona_boot.exe [roms] [frames]   headless boot test (src/main.c)
  game -> daytona.exe [roms]                      the windowed game (src/main_win.c)
Compiler: clang from CLANG_DIR, tools/llvm*/bin, the Virtual-On project's tools, or PATH. SDL3: tools/sdl3/SDL3-*.
Code entry points found at run time (work/i960_known_entries.txt, work/m68k_known_entries.txt) are fed back in.
"""
import concurrent.futures, glob, os, shutil, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import dayimg

W, G = 'work', 'work/gen'


def find_clang():
    cands = [os.environ.get('CLANG_DIR', '')] + sorted(glob.glob('tools/llvm*/bin')) + \
            [r'J:\A Certain Magical Virtual-On Decomp\tools\llvm\bin']
    for d in cands:
        if d and os.path.isfile(os.path.join(d, 'clang.exe')):
            return os.path.join(d, 'clang.exe'), os.path.join(d, 'clang++.exe')
    c = shutil.which('clang')
    if c:
        return c, shutil.which('clang++') or c
    raise SystemExit('no clang found (set CLANG_DIR)')


def run(args):
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode:
        sys.stdout.write(r.stdout[-3000:] + r.stderr[-3000:])
        raise SystemExit('failed: %s' % ' '.join(map(str, args[:3])))
    if r.stdout.strip():
        print('  ' + r.stdout.strip().splitlines()[-1])


def known(name):
    p = os.path.join(W, name)
    if not os.path.exists(p):
        open(p, 'w').close()
    return p


def recompile():
    os.makedirs(G, exist_ok=True)
    prog = dayimg.prog
    img = bytearray(0x240000); img[:len(prog)] = prog; img[0x200000:0x240000] = prog
    open(W + '/code.bin', 'wb').write(img)
    data = dayimg.l32w('epr-16724a.6', 'epr-16725a.7')       # data ROM 0x2800000
    open(W + '/tgp_microcode.bin', 'wb').write(data[0x20:0x1fc0])   # uploaded by 0xfa0
    snd = bytearray()
    for n in ('epr-16720.7', 'epr-16721.8'):
        b = bytearray(open('roms/' + n, 'rb').read()); b[0::2], b[1::2] = b[1::2], b[0::2]; snd += b
    open(W + '/snd.bin', 'wb').write(snd)
    for d in ('i960', 'm68k'):
        shutil.rmtree(os.path.join(G, d), ignore_errors=True)
    print('recompiling i960'); run([sys.executable, 'tools/i960recomp.py', '--plain', '--daytona', W + '/code.bin', G + '/i960', known('i960_known_entries.txt')])
    print('recompiling TGP'); run([sys.executable, 'tools/tgprecomp.py', W + '/tgp_microcode.bin', G + '/tgp.c', '--seed', '58-97'])
    print('recompiling 68000'); run([sys.executable, 'tools/m68krecomp.py', W + '/snd.bin', G + '/m68k', known('m68k_known_entries.txt'), '--base', '0'])


def build(targets):
    cc, cxx = find_clang()
    sdl = sorted(glob.glob('tools/sdl3/SDL3-*'))[-1]
    inc = ['-Isrc', '-Isrc/cpu', '-Isrc/tgp', '-Isrc/snd', '-I' + sdl + '/include']
    FL = ['-O1', '-g', '-std=c11', '-D_CRT_SECURE_NO_WARNINGS', '-Wno-unused-function', '-DM2_DAYTONA'] + inc
    GF = ['-O1', '-std=c11', '-D_CRT_SECURE_NO_WARNINGS', '-Wno-unused-label', '-Wno-unused-variable', '-Wno-unused-function'] + inc
    common = ['src/cpu/i960_rt.c', 'src/board/model2.c', 'src/board/m2io.c', 'src/board/dpram.c', 'src/video/m2geo.c',
              'src/snd/m1snd.c', 'src/snd/m68k_rt.c']
    jobs = [(s, FL, False) for s in common + ['src/main.c', 'src/main_win.c', 'src/video/m2video.c', 'src/video/glload.c',
                                               'src/platform/input_day.c', 'src/platform/ffb.c', 'src/cpu/z80.c']]
    jobs = [j for j in jobs if os.path.exists(j[0])]
    jobs += [(s, GF, False) for s in glob.glob(G + '/i960/*.c') + glob.glob(G + '/m68k/*.c') + [G + '/tgp.c']]
    jobs.append(('src/snd/multipcm.c', ['-O2', '-std=c11', '-D_CRT_SECURE_NO_WARNINGS'], False))
    for s in ('src/snd/ym_wrap.cpp', 'src/snd/ymfm/ymfm_opn.cpp', 'src/snd/ymfm/ymfm_adpcm.cpp', 'src/snd/ymfm/ymfm_ssg.cpp'):
        jobs.append((s, ['-O2', '-std=c++17', '-Isrc/snd/ymfm'], True))
    od = W + '/obj'
    os.makedirs(od, exist_ok=True)
    for o in glob.glob(od + '/*.o'):
        os.remove(o)
    env = dict(os.environ, INCLUDE='')   # Watcom headers on INCLUDE break clang

    def obj(s):
        tag = 'gen_' + s.split('/')[-2] + '_' if s.startswith(G) else ''
        return os.path.join(od, tag + os.path.splitext(os.path.basename(s))[0] + '.o')

    def one(j):
        s, fl, cpp = j
        r = subprocess.run([cxx if cpp else cc] + fl + ['-c', s, '-o', obj(s)], capture_output=True, text=True, env=env)
        return s, r.returncode, r.stderr
    print('compiling %d files' % len(jobs))
    bad = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as ex:
        for s, rc, err in ex.map(one, jobs):
            if rc:
                bad += 1; print('error in %s:\n%s' % (s, err[-2500:]))
    if bad:
        raise SystemExit('%d files failed' % bad)
    objs = sorted(glob.glob(od + '/*.o'))
    sdllib = sdl + '/lib/x64/SDL3.lib'
    def link(exe, drop, libs):
        r = subprocess.run([cxx, '-g', '-o', exe] + [o for o in objs if os.path.basename(o) not in drop] + libs,
                           capture_output=True, text=True, env=env)
        if r.returncode:
            print(r.stdout[-4000:] + r.stderr[-4000:]); raise SystemExit('link failed: ' + exe)
        print('built ' + exe)
    gui = {'main_win.o', 'm2video.o', 'glload.o', 'input_day.o', 'ffb.o', 'z80.o'}
    if 'boot' in targets:
        link(W + '/daytona_boot.exe', gui, [sdllib, '-lwinmm'])
    if 'game' in targets:
        link('daytona.exe', {'main.o'}, [sdllib, '-lopengl32', '-lgdi32', '-luser32', '-lwinmm', '-ldinput8', '-ldxguid',
                                         '-lole32', '-Wl,/subsystem:windows', '-Wl,/entry:mainCRTStartup'])
    dll = sdl + '/lib/x64/SDL3.dll'
    for d in ('SDL3.dll', W + '/SDL3.dll'):
        if not os.path.exists(d):
            shutil.copy(dll, d)


if __name__ == '__main__':
    t = sys.argv[1] if len(sys.argv) > 1 else 'all'
    recompile()
    build(['boot', 'game'] if t == 'all' else [t])
