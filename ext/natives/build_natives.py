#!/usr/bin/env python3
"""
Generates native bindings (Lua/JS/TS/C#/C++/JSON) from the native definitions.

Replaces prebuild_natives.cmd + ext/natives/Makefile + ext/native-doc-gen/build.sh
(which required MSYS2 on Windows) and the natives section of the Linux CI script.

    py -3 ext/natives/build_natives.py                 # full build, as used by prebuild
    python3 ext/natives/build_natives.py --server-only --server-dist /opt/cfx-server
"""

import argparse
import concurrent.futures
import email.utils
import fnmatch
import filecmp
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

IS_WINDOWS = os.name == 'nt'

NATIVES_DIR = Path(__file__).resolve().parent
EXT_DIR = NATIVES_DIR.parent
ROOT_DIR = EXT_DIR.parent

INP_DIR = NATIVES_DIR / 'inp'
OUT_DIR = NATIVES_DIR / 'out'
STASH_DIR = NATIVES_DIR / 'natives_stash'

DOC_GEN_DIR = EXT_DIR / 'native-doc-gen'
DOC_TOOLING_DIR = EXT_DIR / 'native-doc-tooling'
NATIVE_DECLS_DIR = EXT_DIR / 'native-decls'

NATIVES_BASE_URL = 'https://static.cfx.re/natives/'

# local file name -> remote file name
NATIVE_INPUTS = [
    ('natives_global.lua', 'natives.lua'),
    ('natives_rdr3.lua', 'natives_rdr3.lua'),
    ('natives_rdr3_old.lua', 'natives_rdr_tmp.lua'),
    ('natives_global_client_compat.lua', 'natives_global_client_compat.lua'),
    ('natives_rdr3_client_compat.lua', 'natives_rdr3_client_compat.lua'),
]
SERVER_ONLY_INPUTS = ['natives_global.lua']

NODE_MINIMUM_VERSION = '14'

def log(msg):
    print(msg, flush=True)


def remove(path):
    try:
        path.unlink()
    except FileNotFoundError:
        pass


def posix_dir(path):
    return Path(path).as_posix() + '/'


def run(cmd, cwd=None, env=None, stdout=None):
    cmd = [str(c) for c in cmd]
    log('+ ' + ' '.join(cmd))
    subprocess.run(cmd, cwd=str(cwd) if cwd else None, env=env, stdout=stdout, check=True)


# ---------------------------------------------------------------------------
# Downloads
# ---------------------------------------------------------------------------

def fetch(url, dest, only_if_newer=True):
    """
    Downloads url next to dest as '<dest>.new'.
    Returns the path of the new file or None if the server says it is not modified.
    """
    request = urllib.request.Request(url, headers={'User-Agent': 'cfx-build-natives'})

    if only_if_newer and dest.exists():
        request.add_header('If-Modified-Since', email.utils.formatdate(dest.stat().st_mtime, usegmt=True))

    tmp = dest.with_name(dest.name + '.new')

    try:
        with urllib.request.urlopen(request, timeout=120) as response, open(str(tmp), 'wb') as f:
            shutil.copyfileobj(response, f)
    except urllib.error.HTTPError as e:
        remove(tmp)

        if e.code == 304:
            return None

        raise
    except BaseException:
        remove(tmp)
        raise

    return tmp


def update_to_latest(dest, url):
    log('Updating ' + str(dest.relative_to(ROOT_DIR)))

    try:
        new = fetch(url, dest)
    except (urllib.error.URLError, OSError) as e:
        if dest.exists():
            log('\tdownload failed (' + str(e) + '), using the existing file')
            return

        raise

    if new is None:
        log('\tFile is up-to-date.')
        return

    # keep the old file (and its timestamp) when the content didn't change
    if dest.exists() and filecmp.cmp(str(dest), str(new), shallow=False):
        remove(new)
        log('\tNo changes.')
        return

    os.replace(str(new), str(dest))


def update_inputs(server_only):
    INP_DIR.mkdir(parents=True, exist_ok=True)

    for local, remote in NATIVE_INPUTS:
        if server_only and local not in SERVER_ONLY_INPUTS:
            continue

        update_to_latest(INP_DIR / local, NATIVES_BASE_URL + remote)


# ---------------------------------------------------------------------------
# Lua
# ---------------------------------------------------------------------------

class Lua:
    def __init__(self, override=None):
        self.exe = self._find(override)
        self.env = {k: v for k, v in os.environ.items() if k not in ('LUA_PATH', 'LUA_CPATH')}

        if not IS_WINDOWS:
            self._ensure_cfx_module()

    @staticmethod
    def _find(override):
        override = override or os.environ.get('CFX_LUA53')

        if override:
            return override

        if IS_WINDOWS:
            exe = NATIVES_DIR / 'lua53.exe'

            if not exe.exists():
                raise RuntimeError('lua53.exe not found at ' + str(exe))

            return str(exe)

        for name in ('lua5.3', 'lua53', 'lua'):
            found = shutil.which(name)

            if found:
                return found

        raise RuntimeError('Lua 5.3 interpreter not found (tried lua5.3, lua53, lua); use --lua or CFX_LUA53')

    @staticmethod
    def _ensure_cfx_module():
        source = NATIVES_DIR / 'lua_cfx.c'
        module = NATIVES_DIR / 'cfx.so'

        if module.exists() and module.stat().st_mtime >= source.stat().st_mtime:
            return

        include = os.environ.get('CFX_LUA_INCLUDE', '/usr/include/lua5.3/')
        run(['gcc', '-O2', '-shared', '-fpic', '-o', module, '-I' + include, source], cwd=NATIVES_DIR)

    def run(self, args, stdout=None, extra_env=None):
        env = dict(self.env)
        env.update(extra_env or {})
        run([self.exe, 'codegen.lua'] + list(args), cwd=NATIVES_DIR, env=env, stdout=stdout)


# ---------------------------------------------------------------------------
# Codegen jobs (the former Makefile)
# ---------------------------------------------------------------------------

CODEGEN_SCRIPTS = ['codegen.lua', 'codegen_types.lua', 'markdown.lua', 'inp/natives_cfx.lua']


def cs_wrapper(define, with_context_switch=True):
    context = (
        '#if USE_HYPERDRIVE\n'
        'using ContextType = CitizenFX.Core.RageScriptContext;\n'
        '#else\n'
        'using ContextType = CitizenFX.Core.fxScriptContext;\n'
        '#endif\n'
    ) if with_context_switch else 'using ContextType = CitizenFX.Core.fxScriptContext;\n'

    header = '#if {}\n{}\nnamespace CitizenFX.Core.Native\n{{\n'.format(define, context)
    footer = '}\n#endif\n'

    return header.encode('utf-8'), footer.encode('utf-8')


class Job:
    def __init__(self, output, deps, steps, order_only=()):
        self.output = output
        self.deps = [NATIVES_DIR / d for d in deps]
        self.order_only = [NATIVES_DIR / d for d in order_only]
        self.steps = steps

    @property
    def path(self):
        return OUT_DIR / self.output

    def is_up_to_date(self):
        target = self.path

        if not target.exists():
            return False

        mtime = target.stat().st_mtime

        return all(dep.stat().st_mtime <= mtime for dep in self.deps)

    def check_inputs(self):
        for dep in self.deps + self.order_only:
            if not dep.exists():
                raise RuntimeError('{}: missing input {}'.format(self.output, dep))

    def build(self, lua):
        target = self.path
        target.parent.mkdir(parents=True, exist_ok=True)

        tmp = target.with_name(target.name + '.tmp')

        try:
            with open(str(tmp), 'wb') as f:
                for step in self.steps:
                    if isinstance(step, bytes):
                        f.write(step)
                    else:
                        f.flush()
                        lua.run(step, stdout=f)

            os.replace(str(tmp), str(target))
        finally:
            remove(tmp)


class ZipJob(Job):
    """Runs the 'slua' generator into a temp directory and packs the result into a stored (uncompressed) zip."""

    def __init__(self, output, deps, args):
        Job.__init__(self, output, deps, [])
        self.args = args

    def build(self, lua):
        target = self.path
        target.parent.mkdir(parents=True, exist_ok=True)

        work = Path(tempfile.mkdtemp(dir=str(OUT_DIR)))
        tmp = target.with_name(target.name + '.tmp')

        try:
            lua.run(self.args, stdout=subprocess.DEVNULL, extra_env={'NATIVES_DIR': str(work)})

            with zipfile.ZipFile(str(tmp), 'w', zipfile.ZIP_STORED) as z:
                for entry in sorted(work.glob('*.lua')):
                    info = zipfile.ZipInfo(entry.name, date_time=(1980, 1, 1, 0, 0, 0))
                    info.compress_type = zipfile.ZIP_STORED
                    info.external_attr = 0o644 << 16
                    z.writestr(info, entry.read_bytes())

            os.replace(str(tmp), str(target))
        finally:
            shutil.rmtree(str(work), ignore_errors=True)
            remove(tmp)


def stash_names(prefix):
    if not STASH_DIR.exists():
        return []

    return sorted(p.name[len(prefix):-len('.lua')] for p in STASH_DIR.glob(prefix + '*.lua'))


def build_jobs(server_only):
    g = 'inp/natives_global.lua'
    rdr3 = 'inp/natives_rdr3.lua'
    rdr3_old = 'inp/natives_rdr3_old.lua'

    base = CODEGEN_SCRIPTS
    rpc_spec = 'rpc_spec_natives.lua'

    jobs = []

    def add(output, inp, scripts, steps):
        jobs.append(Job(output, [inp] + base + scripts, steps))

    # server
    server_header, server_footer = cs_wrapper('IS_FXSERVER', with_context_switch=False)

    add('NativesServer.cs', g, ['codegen_out_cs.lua', rpc_spec],
        [server_header, [g, 'enum', 'server'], [g, 'cs', 'server'], server_footer])
    jobs.append(Job('v2/NativesServer.cs', [g] + base + ['codegen_out_cs_v2.lua', rpc_spec],
                    [[g, 'cs_v2', 'server']]))
    add('rpc_natives.json', g, ['codegen_out_rpc.lua', rpc_spec], [[g, 'rpc', 'server']])
    add('natives_server.lua', g, ['codegen_out_lua.lua', rpc_spec], [[g, 'lua', 'server']])
    add('natives_server.d.ts', g, ['codegen_out_dts.lua', rpc_spec], [[g, 'dts', 'server']])
    add('natives_server.js', g, ['codegen_out_js.lua', rpc_spec], [[g, 'js', 'server']])
    add('NativesServer.h', g, ['codegen_out_native_lua.lua', rpc_spec], [[g, 'native_lua', 'server']])
    add('NativeTypesServer.h', g, ['codegen_out_pointer_args.lua'], [[g, 'pointer_args', 'server']])

    if server_only:
        return jobs

    jobs.append(ZipJob('natives_server.zip',
                       [g] + base + ['codegen_out_lua.lua', 'codegen_out_slua.lua', rpc_spec],
                       [g, 'slua', 'server']))

    # clients
    five_header, five_footer = cs_wrapper('GTA_FIVE')
    rdr3_header, rdr3_footer = cs_wrapper('IS_RDR3')

    cs_scripts = ['codegen_out_cs.lua', 'codegen_out_enum.lua']
    cs2_scripts = ['codegen_out_cs_v2.lua', 'codegen_out_enum.lua']

    add('NativesFive.cs', g, cs_scripts, [five_header, [g, 'enum'], [g, 'cs'], five_footer])
    add('NativesRDR3.cs', rdr3_old, cs_scripts, [rdr3_header, [rdr3_old, 'enum'], [rdr3_old, 'cs'], rdr3_footer])

    jobs.append(Job('v2/NativesFive.cs', [g] + base + cs2_scripts, [[g, 'cs_v2']],
                    order_only=['inp/natives_global_client_compat.lua']))
    add('v2/NativesRDR3.cs', rdr3, cs2_scripts, [[rdr3, 'cs_v2']])

    native_lua = ['codegen_out_native_lua.lua', rpc_spec]
    add('Natives.h', g, native_lua, [[g, 'native_lua']])
    add('NativesRDR.h', rdr3, native_lua, [[rdr3, 'native_lua']])

    add('NativeTypes.h', g, ['codegen_out_pointer_args.lua'], [[g, 'pointer_args']])
    add('NativeTypesRDR.h', rdr3, ['codegen_out_pointer_args.lua'], [[rdr3, 'pointer_args']])

    # per-stash scripting outputs
    def stash_outputs(out_prefix, stash_prefix, lua_input, extra_lua_deps=()):
        for name in stash_names(stash_prefix):
            out = '{}{}'.format(out_prefix, name)
            stash = 'natives_stash/{}{}.lua'.format(stash_prefix, name)

            jobs.append(Job(out + '.lua', [lua_input] + list(extra_lua_deps) + base + ['codegen_out_lua.lua'],
                            [[lua_input, 'lua']]))
            jobs.append(Job(out + '.d.ts', [lua_input] + base + ['codegen_out_dts.lua'], [[lua_input, 'dts']]))
            jobs.append(Job(out + '.js', [lua_input] + base + ['codegen_out_js.lua'], [[lua_input, 'js']]))
            jobs.append(ZipJob(out + '.zip', [stash, lua_input] + base + ['codegen_out_lua.lua', 'codegen_out_slua.lua'],
                               [stash, 'slua']))

    # note: like the former Makefile, the GTA lua/js/d.ts outputs are generated from the global
    # natives (not from the stash file), only the zip uses the stash file
    stash_outputs('natives_', 'gta_', g, extra_lua_deps=[rdr3])
    stash_outputs('rdr3_', 'rdr3_', rdr3)

    return jobs


def run_jobs(jobs, lua, worker_count, force):
    for job in jobs:
        job.check_inputs()

    pending = [j for j in jobs if force or not j.is_up_to_date()]

    if not pending:
        log('Natives are up-to-date.')
        return

    log('Generating {} of {} natives outputs'.format(len(pending), len(jobs)))

    OUT_DIR.mkdir(parents=True, exist_ok=True)

    failures = []

    def work(job):
        job.build(lua)
        return job

    with concurrent.futures.ThreadPoolExecutor(max_workers=worker_count) as pool:
        futures = {pool.submit(work, job): job for job in pending}

        for future in concurrent.futures.as_completed(futures):
            job = futures[future]

            try:
                future.result()
                log('  done  ' + job.output)
            except Exception as e:
                failures.append((job, e))
                log('  FAILED ' + job.output + ': ' + str(e))

    if failures:
        raise RuntimeError('{} natives output(s) failed to generate: {}'.format(
            len(failures), ', '.join(j.output for j, _ in failures)))


# ---------------------------------------------------------------------------
# Native documentation (the former ext/native-doc-gen/build.sh)
# ---------------------------------------------------------------------------

def extract_tar(archive, dest):
    try:
        import lzma  # noqa: F401 (not available in every Python build)
    except ImportError:
        run(['tar', '-C', dest, '-xf', archive])
        return

    with tarfile.open(str(archive), 'r:*') as tar:
        if hasattr(tarfile, 'data_filter'):
            tar.extractall(str(dest), filter='data')
        else:
            tar.extractall(str(dest))


def node_version(node):
    try:
        result = subprocess.run([str(node), '--version'], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=60)
    except (OSError, subprocess.SubprocessError):
        return None

    return result.stdout.decode('utf-8', 'replace').strip()[1:3] if result.returncode == 0 else None


def run_doc_gen(lua):
    temp_node_dir = None

    try:
        if IS_WINDOWS:
            node = 'node.exe'
        else:
            node = 'node'

        node_ver = node_version(node);
        if node_ver < NODE_MINIMUM_VERSION:
            raise RuntimeError('Found node v{} however node v{} or newer is required in order to build natives. '.format(node_ver, NODE_VERSION))

        yarn = [node, DOC_GEN_DIR / 'yarn_cli.js', '--mutex', 'network']

        # install yarn deps
        run(yarn, cwd=DOC_TOOLING_DIR)

        md_dir = NATIVE_DECLS_DIR / 'native_md'
        md_dir.mkdir(parents=True, exist_ok=True)

        lua.run(['inp/natives_global.lua', 'markdown', 'server', 'rpc'],
                extra_env={'NATIVES_MD_DIR': posix_dir(md_dir)})

        out = DOC_GEN_DIR / 'out'
        out.mkdir(parents=True, exist_ok=True)

        libclang = out / 'libclang.dll'

        if IS_WINDOWS:
            shutil.copy2(str(DOC_GEN_DIR / 'libclang.dll'), str(libclang))

        try:
            # libclang.dll is resolved through the DLL search path, the tests don't run from out/
            test_env = dict(os.environ)

            if IS_WINDOWS:
                test_env['PATH'] = str(DOC_GEN_DIR) + os.pathsep + test_env.get('PATH', '')

            run([node, DOC_TOOLING_DIR / 'index.js', posix_dir(NATIVE_DECLS_DIR)], cwd=out)

            INP_DIR.mkdir(parents=True, exist_ok=True)
            new_cfx = INP_DIR / 'natives_cfx_new.lua'

            env = dict(os.environ)
            env['NODE_PATH'] = str(DOC_TOOLING_DIR / 'node_modules') + os.sep

            with open(str(new_cfx), 'wb') as f:
                run([node, DOC_TOOLING_DIR / 'build-template.js', 'lua', 'CFX'], cwd=out, env=env, stdout=f)
        finally:
            remove(libclang)

        shutil.copy2(str(out / 'natives_test.json'), str(DOC_GEN_DIR / 'natives_cfx.json'))

        # only touch natives_cfx.lua when its content changed, to not trigger a regeneration
        cfx_lua = INP_DIR / 'natives_cfx.lua'

        if not cfx_lua.exists() or not filecmp.cmp(str(new_cfx), str(cfx_lua), shallow=False):
            shutil.copy2(str(new_cfx), str(cfx_lua))
    finally:
        if temp_node_dir is not None:
            shutil.rmtree(str(temp_node_dir), ignore_errors=True)


# ---------------------------------------------------------------------------
# Publishing (the former xcopy block)
# ---------------------------------------------------------------------------

def destinations(server_dist):
    scripting = (Path(server_dist) / 'citizen' / 'scripting') if server_dist else (ROOT_DIR / 'data' / 'shared' / 'citizen' / 'scripting')

    # (glob on the path relative to out/, destination); first match wins
    rules = []

    if server_dist:
        rules += [
            ('natives_server.lua', scripting / 'lua'),
            ('natives_server.js', scripting / 'v8'),
            ('natives_server.d.ts', scripting / 'v8'),
            ('rpc_natives.json', scripting),
        ]

    rules += [
        ('v2/*.cs', ROOT_DIR / 'code' / 'client' / 'clrcore-v2' / 'Native'),
        ('*.cs', ROOT_DIR / 'code' / 'client' / 'clrcore'),
        ('*.lua', scripting / 'lua'),
        ('*.zip', scripting / 'lua'),
        ('*.js', scripting / 'v8'),
        ('*.d.ts', scripting / 'v8'),
        ('rpc_natives.json', scripting),
        ('NativeTypes*.h', ROOT_DIR / 'code' / 'components' / 'citizen-scripting-core' / 'src'),
        ('Natives*.h', ROOT_DIR / 'code' / 'components' / 'citizen-scripting-lua' / 'src'),
    ]

    return rules


def publish(jobs, server_dist):
    rules = destinations(server_dist)

    # always copied: the files are within the build cache, it is easier to copy them than to cache their copies;
    # timestamps are preserved so dependent components are not rebuilt unless the content changes
    for job in jobs:
        for pattern, dest in rules:
            if fnmatch.fnmatch(job.output, pattern):
                dest.mkdir(parents=True, exist_ok=True)
                shutil.copy2(str(job.path), str(dest / Path(job.output).name))
                break
        else:
            raise RuntimeError('no destination for ' + job.output)


# ---------------------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--server-only', action='store_true', help='only generate what the Linux server build needs')
    parser.add_argument('--server-dist', metavar='DIR',
                        help='write server scripting files into DIR/citizen/scripting instead of data/shared')
    parser.add_argument('--skip-download', action='store_true', help='do not fetch the native definitions')
    parser.add_argument('--skip-doc-gen', action='store_true', help='do not run native-doc-gen')
    parser.add_argument('--no-publish', action='store_true', help='only generate into ext/natives/out')
    parser.add_argument('--force', action='store_true', help='regenerate everything regardless of timestamps')
    parser.add_argument('--lua', metavar='EXE', help='Lua 5.3 interpreter (default: lua53.exe or lua5.3)')
    parser.add_argument('-j', '--jobs', type=int, default=min(os.cpu_count() or 4, 8))
    args = parser.parse_args()

    try:
        lua = Lua(args.lua)

        if not args.skip_download:
            update_inputs(args.server_only)

        if not args.skip_doc_gen:
            run_doc_gen(lua)

        jobs = build_jobs(args.server_only)
        run_jobs(jobs, lua, max(args.jobs, 1), args.force)

        if not args.no_publish:
            publish(jobs, args.server_dist)
    except subprocess.CalledProcessError as e:
        log('error: command failed with exit code {}: {}'.format(e.returncode, ' '.join(str(c) for c in e.cmd)))
        return 1
    except (RuntimeError, OSError, urllib.error.URLError) as e:
        log('error: ' + str(e))
        return 1

    return 0


if __name__ == '__main__':
    sys.exit(main())
