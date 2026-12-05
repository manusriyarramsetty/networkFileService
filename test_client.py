
import socket

HOST = "127.0.0.1"
PORT = 8080


def recv_field(sock):
    """Receive one | terminated field."""
    data = bytearray()

    while True:
        char = sock.recv(1)

        if not char:
            raise ConnectionError("Server disconnected")

        if char == b"|":
            return bytes(data)

        data.extend(char)


def recv_exact(sock, length):
    """Receive exactly length bytes."""
    data = bytearray()

    while len(data) < length:
        chunk = sock.recv(length - len(data))

        if not chunk:
            raise ConnectionError("Server disconnected")

        data.extend(chunk)

    return bytes(data)


def receive_response(sock):
    """Read one complete server response."""
    response_type = recv_field(sock).decode()

    if response_type == "OK":
        print("Server: OK (success)")

    elif response_type == "ER":
        error_code = recv_field(sock).decode()
        print(f"Server: ER (error {error_code})")

    elif response_type == "TX":
        length = int(recv_field(sock).decode())
        data = recv_exact(sock, length)

        # Consume the final vertical bar
        ending = sock.recv(1)

        if ending != b"|":
            raise ConnectionError("Invalid TX response ending")

        print(f"Server: TX ({length} bytes)")

        if data:
            print("Data:")
            print(data.decode(errors="replace"))
        else:
            print("(empty response)")

    else:
        print(f"Unknown response: {response_type}")


def main():
    print(f"Connecting to {HOST}:{PORT}...")

    try:
        sock = socket.create_connection((HOST, PORT), timeout=5)
        sock.settimeout(5)

    except OSError as e:
        print(f"Connection failed: {e}")
        return

    print("Connected successfully!")
    print("\nAvailable commands:")
    print("  li                 - List directory")
    print("  op R 1 filename    - Open file for reading")
    print("  op W 2 filename    - Open file for writing")
    print("  re 1 100           - Read 100 bytes from fd 1")
    print("  wr 2 hello         - Write 'hello' to fd 2")
    print("  cl 1               - Close fd 1")
    print("  quit               - Disconnect")

    try:
        while True:
            command = input("\nclient> ").strip()

            if not command:
                continue

            if command.lower() == "quit":
                break

            parts = command.split(maxsplit=3)
            cmd = parts[0].lower()

            try:
                if cmd == "li":
                    message = b"LI|"

                elif cmd == "op":
                    if len(parts) != 4:
                        print("Usage: op R/W fd filename")
                        continue

                    mode, fd, filename = parts[1:]

                    if mode not in ("R", "W"):
                        print("Mode must be R or W")
                        continue

                    message = f"OP|{mode}|{fd}|{filename}|".encode()

                elif cmd == "cl":
                    if len(parts) != 2:
                        print("Usage: cl fd")
                        continue

                    message = f"CL|{parts[1]}|".encode()

                elif cmd == "re":
                    if len(parts) != 3:
                        print("Usage: re fd count")
                        continue

                    message = f"RE|{parts[1]}|{parts[2]}|".encode()

                elif cmd == "wr":
                    if len(parts) < 3:
                        print("Usage: wr fd data")
                        continue

                    fd = parts[1]
                    data = parts[2].encode()

                    message = (
                        f"WR|{fd}|{len(data)}|".encode()
                        + data
                        + b"|"
                    )

                else:
                    print("Unknown command.")
                    continue

                sock.sendall(message)
                receive_response(sock)

            except (OSError, ValueError, ConnectionError) as e:
                print(f"Communication error: {e}")
                break

    except (KeyboardInterrupt, EOFError):
        print("\nDisconnecting...")

    finally:
        sock.close()
        print("Disconnected.")


if __name__ == "__main__":
    main()
