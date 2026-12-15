#!/usr/bin/env python3
"""
Uploads a symbol store directory to the symbol server over SFTP.

Replaces `rsync -r -a -v -e $RSH_SYMBOLS_COMMAND ./ $SSH_SYMBOLS_TARGET` (which required MSYS2 on Windows).
Reads the same environment variables so existing CI configuration keeps working:

    SSH_SYMBOLS_TARGET     [user@]host:/remote/path   (same syntax as rsync)
    RSH_SYMBOLS_COMMAND    e.g. "ssh -p 22 -o StrictHostKeyChecking=no"; -p, -l, -i, -o Port/User/IdentityFile/
                           StrictHostKeyChecking/UserKnownHostsFile are honoured, everything else is ignored.

Optional:
    SYMBOLS_SSH_KEY        path to a private key (same as -i)
    SYMBOLS_SSH_PASSWORD   password or key passphrase

Like rsync without --delete, files are only ever added or overwritten on the server. Files that already exist with
the same size are skipped, as paths in a symbol store are content-addressed (<name>/<hash>/<name>); the symstore
admin files (000Admin/, pingme.txt) change over time and are always uploaded.

Requires: pip install paramiko
"""

import argparse
import concurrent.futures
import getpass
import os
import posixpath
import shlex
import stat
import sys
import threading
from pathlib import Path

try:
    import paramiko
except ImportError:
    print('error: the paramiko module is required, install it with: py -3 -m pip install paramiko')
    sys.exit(2)

ALWAYS_UPLOAD_PREFIXES = ('000Admin/', 'pingme.txt')


class Target:
    def __init__(self, user, host, path):
        self.user = user
        self.host = host
        self.path = path


def parse_target(value):
    # rsync syntax: [user@]host:path, a leading drive letter (C:\...) is a local path in rsync, never valid here
    if ':' not in value or (len(value) > 1 and value[1] == ':' and value[2:3] in ('\\', '/')):
        raise ValueError('SSH_SYMBOLS_TARGET must look like [user@]host:/path, got: ' + repr(value))

    left, path = value.split(':', 1)
    user = None
    host = left

    if '@' in left:
        user, host = left.rsplit('@', 1)

    host = host.strip('[]')

    return Target(user, host, path or '.')


def parse_ssh_command(value):
    opts = {'port': None, 'user': None, 'key': None, 'strict': True, 'known_hosts': None}

    if not value:
        return opts

    args = shlex.split(value, posix=True)

    def apply_option(opt):
        key, _, val = opt.partition('=')
        key = key.strip().lower()
        val = val.strip()

        if key == 'port':
            opts['port'] = int(val)
        elif key == 'user':
            opts['user'] = val
        elif key == 'identityfile':
            opts['key'] = os.path.expanduser(val)
        elif key == 'stricthostkeychecking':
            opts['strict'] = val.lower() not in ('no', 'off', 'false', 'accept-new')
        elif key == 'userknownhostsfile':
            opts['known_hosts'] = os.path.expanduser(val)

    i = 0

    while i < len(args):
        arg = args[i]

        if arg == '-p' and i + 1 < len(args):
            opts['port'] = int(args[i + 1]); i += 2
        elif arg.startswith('-p') and arg[2:].isdigit():
            opts['port'] = int(arg[2:]); i += 1
        elif arg == '-l' and i + 1 < len(args):
            opts['user'] = args[i + 1]; i += 2
        elif arg == '-i' and i + 1 < len(args):
            opts['key'] = os.path.expanduser(args[i + 1]); i += 2
        elif arg == '-o' and i + 1 < len(args):
            apply_option(args[i + 1]); i += 2
        elif arg.startswith('-o') and len(arg) > 2:
            apply_option(arg[2:]); i += 1
        else:
            i += 1

    return opts


def load_ssh_config(host):
    path = Path.home() / '.ssh' / 'config'
    config = {}

    if path.exists():
        parser = paramiko.SSHConfig()

        with open(str(path)) as f:
            parser.parse(f)

        config = parser.lookup(host)

    return config


def connect(target, ssh):
    config = load_ssh_config(target.host)

    hostname = config.get('hostname', target.host)
    port = ssh['port'] or int(config.get('port', 22))
    user = target.user or ssh['user'] or config.get('user') or getpass.getuser()

    key_files = []

    for candidate in (ssh['key'], os.environ.get('SYMBOLS_SSH_KEY')):
        if candidate:
            key_files.append(candidate)

    key_files += config.get('identityfile', [])

    client = paramiko.SSHClient()

    if ssh['known_hosts']:
        client.load_host_keys(ssh['known_hosts'])
    else:
        client.load_system_host_keys()

    client.set_missing_host_key_policy(paramiko.RejectPolicy() if ssh['strict'] else paramiko.AutoAddPolicy())

    password = os.environ.get('SYMBOLS_SSH_PASSWORD')

    kwargs = dict(
        hostname=hostname,
        port=port,
        username=user,
        password=password,
        passphrase=password,
        key_filename=[os.path.expanduser(k) for k in key_files] or None,
        look_for_keys=True,
        allow_agent=True,
        timeout=30,
        banner_timeout=30,
        auth_timeout=30,
    )

    print('Connecting to {}@{}:{}'.format(user, hostname, port), flush=True)
    client.connect(**kwargs)

    transport = client.get_transport()
    transport.set_keepalive(15)

    return client


class Uploader:
    def __init__(self, client, local_root, remote_root, workers, verbose):
        self.client = client
        self.transport = client.get_transport()
        self.local_root = local_root
        self.remote_root = remote_root
        self.workers = workers
        self.verbose = verbose

        self._local = threading.local()
        self._lock = threading.Lock()
        self._known_dirs = set()

        self.uploaded = 0
        self.skipped = 0
        self.bytes = 0

    def sftp(self):
        # one SFTP channel per worker thread
        sftp = getattr(self._local, 'sftp', None)

        if sftp is None:
            sftp = paramiko.SFTPClient.from_transport(self.transport)
            self._local.sftp = sftp

        return sftp

    def mkdirs(self, sftp, remote_dir):
        with self._lock:
            if remote_dir in self._known_dirs:
                return

        parts = []
        current = remote_dir

        while current not in ('', '/', '.') and current not in self._known_dirs:
            try:
                attr = sftp.stat(current)

                if not stat.S_ISDIR(attr.st_mode):
                    raise IOError('{} exists on the server and is not a directory'.format(current))

                break
            except FileNotFoundError:
                parts.append(current)
                current = posixpath.dirname(current)

        for d in reversed(parts):
            try:
                sftp.mkdir(d)
            except IOError:
                # created concurrently by another worker?
                if not stat.S_ISDIR(sftp.stat(d).st_mode):
                    raise

        with self._lock:
            self._known_dirs.add(remote_dir)

    def upload_dir(self, local_dir, files):
        """Uploads all the files of a single directory."""
        sftp = self.sftp()

        rel_dir = local_dir.relative_to(self.local_root).as_posix()
        remote_dir = self.remote_root if rel_dir == '.' else posixpath.join(self.remote_root, rel_dir)

        self.mkdirs(sftp, remote_dir)

        remote_sizes = {a.filename: a.st_size for a in sftp.listdir_attr(remote_dir) if not stat.S_ISDIR(a.st_mode)}

        for name in files:
            local_path = local_dir / name
            rel = (name if rel_dir == '.' else rel_dir + '/' + name)
            size = local_path.stat().st_size

            if remote_sizes.get(name) == size and not rel.startswith(ALWAYS_UPLOAD_PREFIXES):
                with self._lock:
                    self.skipped += 1

                continue

            remote_path = posixpath.join(remote_dir, name)
            tmp_path = posixpath.join(remote_dir, '.' + name + '.part')

            # upload to a temporary name and rename, so the server never sees partial files
            sftp.put(str(local_path), tmp_path, confirm=False)

            try:
                sftp.posix_rename(tmp_path, remote_path)
            except IOError:
                try:
                    sftp.remove(remote_path)
                except IOError:
                    pass

                sftp.rename(tmp_path, remote_path)

            mtime = int(local_path.stat().st_mtime)
            sftp.utime(remote_path, (mtime, mtime))

            with self._lock:
                self.uploaded += 1
                self.bytes += size

            if self.verbose:
                print(rel, flush=True)

    def run(self):
        directories = []

        for dirpath, dirnames, filenames in os.walk(str(self.local_root)):
            dirnames.sort()

            if filenames:
                directories.append((Path(dirpath), sorted(filenames)))
            else:
                directories.append((Path(dirpath), []))

        with concurrent.futures.ThreadPoolExecutor(max_workers=self.workers) as pool:
            futures = [pool.submit(self.upload_dir, d, f) for d, f in directories]

            for future in concurrent.futures.as_completed(futures):
                future.result()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('directory', help='local directory whose contents are uploaded')
    parser.add_argument('--target', default=os.environ.get('SSH_SYMBOLS_TARGET'), help='default: $SSH_SYMBOLS_TARGET')
    parser.add_argument('--ssh-command', default=os.environ.get('RSH_SYMBOLS_COMMAND'),
                        help='default: $RSH_SYMBOLS_COMMAND')
    parser.add_argument('-j', '--jobs', type=int, default=4, help='parallel SFTP channels (default: 4)')
    parser.add_argument('-q', '--quiet', action='store_true', help='do not list every uploaded file')
    args = parser.parse_args()

    local_root = Path(args.directory).resolve()

    if not local_root.is_dir():
        print('error: not a directory: ' + str(local_root))
        return 1

    if not args.target:
        print('error: SSH_SYMBOLS_TARGET is not set')
        return 1

    try:
        target = parse_target(args.target)
        ssh = parse_ssh_command(args.ssh_command)
        client = connect(target, ssh)
    except (ValueError, paramiko.SSHException, OSError) as e:
        print('error: could not connect: {}'.format(e))
        return 1

    try:
        uploader = Uploader(client, local_root, target.path, max(args.jobs, 1), not args.quiet)
        uploader.run()
    except (paramiko.SSHException, OSError) as e:
        print('error: upload failed: {}'.format(e))
        return 1
    finally:
        client.close()

    print('Uploaded {} file(s) ({:.1f} MiB), {} already up-to-date'.format(
        uploader.uploaded, uploader.bytes / 1048576.0, uploader.skipped))

    return 0


if __name__ == '__main__':
    sys.exit(main())
