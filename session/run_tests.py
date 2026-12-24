"""Build the standalone Windows session tests and run actual loopback probes."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import random
import re
import shutil
import socket
import subprocess
from contextlib import nullcontext
from threading import Thread
import time
import uuid


HERE = Path(__file__).resolve().parent
DEFAULT_MINGW = Path('C:/msys64/mingw64/bin/g++.exe')


def report_to(output, name, data):
    (output / name).write_text(json.dumps(data, indent=2) + '\n', encoding='utf-8')


def run_logged(command, env, log, cwd):
    with log.open('wb') as handle:
        result = subprocess.run(command, env=env, cwd=cwd, stdout=handle, stderr=subprocess.STDOUT,
                                timeout=60, check=False)
    if result.returncode:
        raise RuntimeError(f'Command exited with {result.returncode}. See {log}')


class DelayRelay:
    # Delays stream chunks between two test processes without changing byte order.
    def __init__(self, upstream, delay_ms, jitter_ms):
        self.upstream = upstream
        self.delay = delay_ms / 1000
        self.jitter = jitter_ms / 1000
        self.error = None

    def __enter__(self):
        self.listener = socket.socket()
        self.listener.bind(('127.0.0.1', 0))
        self.listener.settimeout(10)
        self.listener.listen(1)
        self.thread = Thread(target=self.relay, daemon=True)
        self.thread.start()
        return self.listener.getsockname()[1]

    def __exit__(self, exception_type, *_):
        self.thread.join(5)
        self.listener.close()
        if exception_type is None and (self.error or self.thread.is_alive()):
            raise RuntimeError(f'Latency relay failed: {self.error or "timeout"}')

    def relay(self):
        try:
            client, _ = self.listener.accept()
            with client, socket.create_connection(('127.0.0.1', self.upstream), timeout=10) as host:
                client.settimeout(10)
                up = Thread(target=self.pump, args=(client, host, 1), daemon=True)
                up.start()
                self.pump(host, client, 2)
                up.join(10)
                if up.is_alive():
                    self.error = 'upstream direction did not close'
        except OSError as error:
            self.error = error

    def pump(self, source, destination, seed):
        noise = random.Random(seed)
        try:
            while data := source.recv(4096):
                time.sleep(max(0, self.delay + noise.uniform(-self.jitter, self.jitter)))
                destination.sendall(data)
            destination.shutdown(socket.SHUT_WR)
        except OSError as error:
            self.error = error


def process_probe(executable, output, env, rtt_ms=0, jitter_ms=0, discovery=False, retry_host=None):
    host_log = output / 'host.log'
    client_log = output / 'client.log'
    with host_log.open('wb') as stream:
        host_mode = '--host-lan-probe' if discovery else '--host-probe'
        join_mode = '--join-lan-probe' if discovery else '--join-probe'
        if retry_host:
            host_mode = '--host-dedicated-retry-probe' if retry_host == 'dedicated' else '--host-retry-probe'
            join_mode = '--join-retry-probe'
        host = subprocess.Popen([str(executable), host_mode, '0'], env=env, stdout=stream,
                                stderr=subprocess.STDOUT, cwd=output, creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                match = re.search(rb'Listening on 127\.0\.0\.1:(\d+)', host_log.read_bytes())
                if match:
                    port = int(match[1])
                    break
                if host.poll() is not None:
                    raise RuntimeError(f'Host probe exited with {host.returncode}. See {host_log}')
                time.sleep(0.025)
            else:
                raise RuntimeError(f'Host probe did not report its bound port. See {host_log}')
            relay = DelayRelay(port, rtt_ms / 2, jitter_ms) if rtt_ms else nullcontext(port)
            with relay as client_port:
                run_logged([str(executable), join_mode, str(client_port)], env, client_log, output)
                if host.wait(timeout=10):
                    raise RuntimeError(f'Host probe exited with {host.returncode}. See {host_log}')
        finally:
            if host.poll() is None:
                host.terminate()
                host.wait(timeout=5)
    return port


def response_sample(output, rtt_ms, jitter_ms):
    match = re.search(rb'Response sample ms=(\d+) peak_send_bytes=(\d+)', (output / 'client.log').read_bytes())
    if not match:
        raise RuntimeError(f'No latency sample recorded in {output}')
    return {'nominal_rtt_ms': rtt_ms, 'one_way_jitter_ms': jitter_ms,
            'input_to_state_ms': int(match[1]), 'peak_client_send_bytes': int(match[2])}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compiler', type=Path, default=DEFAULT_MINGW if DEFAULT_MINGW.is_file() else shutil.which('g++'))
    parser.add_argument('--out', type=Path)
    parser.add_argument('--bind-address', help='Also verify a manual lobby on this existing local IPv4 address')
    parser.add_argument('--latency', action='store_true', help='Also measure two-process transport through local delay relays')
    args = parser.parse_args()
    if os.name != 'nt':
        parser.error('this probe builds and runs Windows Winsock binaries')
    if not args.compiler:
        parser.error('point --compiler at a MinGW g++.exe installation')
    compiler = Path(args.compiler).resolve(strict=True)
    output = (args.out or HERE.parent / ('build-session-' + uuid.uuid4().hex[:12])).resolve()
    output.mkdir(parents=True, exist_ok=False)
    executable = output / 'tfe_coop_session_tests.exe'
    env = {**os.environ, 'PATH': str(compiler.parent) + os.pathsep + os.environ.get('PATH', '')}
    sources = [str(HERE / name) for name in ('session.cpp', 'tests.cpp')]
    command = [str(compiler), '-std=c++17', '-O2', '-Wall', '-Wextra', '-Wpedantic', '-Werror',
               '-static-libgcc', '-static-libstdc++', *sources, '-lws2_32', '-lbcrypt', '-liphlpapi', '-o', str(executable)]
    version = subprocess.check_output([str(compiler), '--version'], env=env, text=True).splitlines()[0]
    report = {'compiler': version, 'command': command}
    try:
        run_logged(command, env, output / 'build.log', output)
        run_logged([str(executable)], env, output / 'session-tests.log', output)
        port = process_probe(executable, output, env)
        lan = output / 'lan-discovery'
        lan.mkdir()
        discovery_port = process_probe(executable, lan, env, discovery=True)
        if args.bind_address:
            run_logged([str(executable), '--lobby', args.bind_address], env, output / 'bound-lobby.log', output)
        samples = []
        retry_samples = []
        if args.latency:
            samples.append(response_sample(output, 0, 0))
            for rtt_ms, jitter_ms in [(50, 0), (100, 0), (225, 0), (225, 12)]:
                delayed = output / f'delay-{rtt_ms}-{jitter_ms}'
                delayed.mkdir()
                process_probe(executable, delayed, env, rtt_ms, jitter_ms)
                sample = response_sample(delayed, rtt_ms, jitter_ms)
                if sample['input_to_state_ms'] < rtt_ms - 2 * jitter_ms - 5:
                    raise RuntimeError(f'Expected the relay to delay this sample: {sample}')
                samples.append(sample)
            rtt_ms, jitter_ms = 225, 12
            for hosting in ('ordinary', 'dedicated'):
                delayed = output / f'retry-delay-{hosting}'
                delayed.mkdir()
                process_probe(executable, delayed, env, rtt_ms, jitter_ms, retry_host=hosting)
                match = re.search(rb'Failure sample ms=(\d+) synchronized mission=(\d+)', (delayed / 'client.log').read_bytes())
                if not match or int(match[1]) < rtt_ms - 2 * jitter_ms - 5 or int(match[2]) != 4:
                    raise RuntimeError(f'No synchronized failure sample under delay in {delayed}')
                retry_samples.append({'host': hosting, 'nominal_rtt_ms': rtt_ms, 'one_way_jitter_ms': jitter_ms,
                                      'input_to_failure_ms': int(match[1]), 'mission': int(match[2])})
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        report_to(output, 'results.json', {**report, 'status': 'failed', 'error': str(error)})
        raise SystemExit(str(error)) from None
    report_to(output, 'results.json', {**report, 'status': 'passed', 'loopback_processes': 2,
                                      'loopback_port': port, 'network_slots_tested': 32, 'campaign_slots_tested': 8,
                                      'competitive_seat_counts': [2, 4, 8, 12, 16, 24, 32],
                                      'discovered_loopback_port': discovery_port,
                                      'additional_manual_bind': args.bind_address, 'latency': samples, 'retry_latency': retry_samples,
                                      'executable_sha256': hashlib.sha256(executable.read_bytes()).hexdigest()})
    print((output / 'session-tests.log').read_text(encoding='ascii').strip())
    print((output / 'host.log').read_text(encoding='ascii').strip())
    print((output / 'client.log').read_text(encoding='ascii').strip())
    print((lan / 'client.log').read_text(encoding='ascii').strip())
    if args.bind_address:
        print((output / 'bound-lobby.log').read_text(encoding='ascii').strip())
    print(output)


if __name__ == '__main__':
    main()
