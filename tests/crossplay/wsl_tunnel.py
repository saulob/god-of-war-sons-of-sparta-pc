# A TCP port on this Linux's loopback carried over stdin and stdout: the lobby on the PC, as its own PC sees it.
# First line: the port. Then frames both ways: u32 connection, u32 length, bytes; length 0 closes.
import os
import socket
import struct
import sys
import threading

listener = socket.create_server(("127.0.0.1", 0))
connections = {}
lock = threading.Lock()


def send(identity, data):
    with lock:
        sys.stdout.buffer.write(struct.pack("<II", identity, len(data)) + data)
        sys.stdout.buffer.flush()


def forward(identity, connection):
    try:
        while data := connection.recv(16384):
            send(identity, data)
    except OSError:
        pass
    if connections.pop(identity, None):
        send(identity, b"")
    connection.close()


def accept():
    identity = 0
    while True:
        connection, _ = listener.accept()
        connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        identity += 1
        connections[identity] = connection
        threading.Thread(target=forward, args=(identity, connection), daemon=True).start()


print(listener.getsockname()[1], flush=True)
threading.Thread(target=accept, daemon=True).start()
while len(header := sys.stdin.buffer.read(8)) == 8:
    identity, length = struct.unpack("<II", header)
    data = sys.stdin.buffer.read(length)
    connection = connections.get(identity) if length else connections.pop(identity, None)
    try:
        if connection and length:
            connection.sendall(data)
        elif connection:
            connection.shutdown(socket.SHUT_RDWR)
    except OSError:
        pass
os._exit(0)
