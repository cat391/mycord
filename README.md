# Mycord

Mycord is a multithreaded TCP chat client written in C for Linux. It connects to a custom chat server using a binary message protocol over IPv4, supporting real-time messaging, @mention highlighting, signal-safe shutdown, and an optional TUI mode with scrollable message history.

## Highlights

- Real-time chat over TCP IPv4 with a custom 1,064-byte binary protocol
- Multithreaded architecture using pthreads for concurrent send/receive
- Signal handling (SIGINT/SIGTERM) with graceful logout and resource cleanup
- @mention detection with ANSI color highlighting and terminal bell alerts
- Optional TUI mode with a fixed input bar, scrollable message history, and box-drawn UI

## Tech Stack

- **C** (POSIX sockets, pthreads, signal handling)
- **Python** (test server)
- **Linux/Unix** systems programming

## Architecture

The client uses two threads: the main thread reads user input from STDIN and sends messages, while a spawned pthread continuously receives and renders incoming messages. A packed struct maps directly to the protocol's memory layout for efficient serialization.

Message types include `LOGIN`, `LOGOUT`, `MESSAGE_SEND` (outbound) and `MESSAGE_RECV`, `SYSTEM`, `DISCONNECT` (inbound). Timestamps are parsed from UNIX time and formatted with `strftime`. Incoming messages are color-coded by type using ANSI escape sequences.

### TUI Mode

When launched with `--tui`, the client switches to an alternate terminal buffer with raw input mode. Messages scroll upward in the main area while the input field stays fixed at the bottom inside a box-drawn frame. Arrow keys allow scrolling through message history.

## Usage

### Compiling

```bash
gcc client.c -o client -pthread
```

### Running

```bash
# Connect to a local server
python3 server.py
./client --port <port>

# Connect to a remote server via domain
./client --domain mycord.devic.dev

# Enable TUI mode
./client --domain mycord.devic.dev --tui

# Disable mention alerts
./client --port 8080 --quiet
```

### Options

| Flag | Description | Default |
|------|-------------|---------|
| `--help` | Show help message and exit | — |
| `--port PORT` | Port to connect to | 8080 |
| `--ip IP` | IPv4 address to connect to | 127.0.0.1 |
| `--domain DOMAIN` | Domain name (DNS resolved, mutually exclusive with --ip) | — |
| `--quiet` | Disable @mention highlighting and alerts | off |
| `--tui` | Enable text UI mode | off |
