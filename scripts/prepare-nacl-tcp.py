#!/usr/bin/env python3
"""Let the receiver choose the TCP receive buffer in a build copy of Pepper47's nacl_io."""
from pathlib import Path
import sys


def patch(source):
    old = 'const size_t kDefaultFifoSize = kMaxPacketSize * 8;\n'
    if source.count(old) != 1:
        raise ValueError('Unexpected Pepper47 TCP buffer size; review SDK changes')
    # Outside the anonymous namespace: the receiver sets it before it listens.
    source = source.replace('namespace nacl_io {', 'extern "C" { size_t airtizen_tcp_accept_buffer = 0; }\n\nnamespace nacl_io {', 1)
    old = ('    : SocketNode(SOCK_STREAM, filesystem, socket),\n'
           '      emitter_(new TcpEventEmitter(kDefaultFifoSize, kDefaultFifoSize)),\n')
    if source.count(old) != 1 or source.count('airtizen_tcp_accept_buffer') != 1:
        raise ValueError('Unexpected Pepper47 accepted TCP socket')
    return source.replace(old, old.replace('TcpEventEmitter(kDefaultFifoSize,',
        'TcpEventEmitter(airtizen_tcp_accept_buffer ? airtizen_tcp_accept_buffer : kDefaultFifoSize,'))


if __name__ == '__main__':
    Path(sys.argv[2]).write_text(patch(Path(sys.argv[1]).read_text()))
