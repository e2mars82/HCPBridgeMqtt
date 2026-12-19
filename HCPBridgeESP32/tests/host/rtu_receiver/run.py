"""PC-only RTU regression. Run with CXX set to a host g++ if it is not on PATH.

The patched receiver is tested against short/oversized/corrupt frames. The old
4.1.0 task is run in a subprocess with a timeout to reproduce its backlog hang.
No firmware is built and no serial port or network device is accessed.
"""
from pathlib import Path
import os
import subprocess
import tempfile

folder = Path(__file__).resolve().parent
project = folder.parents[2]
compiler = os.environ.get('CXX', 'g++')
with tempfile.TemporaryDirectory() as temp:
    binary = Path(temp)/('test_receiver.exe' if os.name == 'nt' else 'test_receiver')
    command = [compiler, '-std=c++11', '-I'+str(folder), '-I'+str(project/'src'),
               str(folder/'test_receiver.cpp'), '-o', str(binary)]
    if os.name == 'nt':
        command.insert(2, '-static')
    subprocess.run(command, check=True)
    try:
        subprocess.run([str(binary), 'upstream-backlog'], check=True, timeout=1)
        raise RuntimeError('Expected the unpatched 300-byte receive-loop hang')
    except subprocess.TimeoutExpired:
        print('REPRODUCED: unpatched RTU task hangs on a 300-byte receive backlog.', flush=True)
    subprocess.run([str(binary)], timeout=3, check=True)
