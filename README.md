# Network Speed Logger

A background C++ application that continuously tests internet connection quality and visualises the results through a self-hosted web dashboard. Built to understand exactly when and why my home Wi-Fi connection felt inconsistent - and to learn raw network programming in C++ along the way.

Everything runs locally on your machine, with no need for cloud access or third-party services.

![Dashboard](screenshots/dashboard.png)

## What it does

The app runs quietly in the background and, every 10 minutes, measures four things about the connection:

- **Download speed** (Mbps) - measured by downloading a 10MB file over a raw TCP socket and timing it
- **Latency** (ms) - average round-trip time across 10 TCP handshakes to `1.1.1.1`
- **Jitter** (ms) - how much that latency varies between consecutive pings
- **Packet loss** (%) - percentage of connection attempts that fail or time out

Every result is saved to a local SQLite database. A web dashboard at `localhost:8080` reads from that database and displays the data live - stat cards, line charts, a day/hour heatmap, and a results table - refreshing automatically every 60 seconds.

![Heatmap](screenshots/heatmap.png)

## Why I built it

I’m a student in Dublin and noticed my Wi-Fi getting noticeably worse during certain parts of the week, especially while gaming in the evenings. Rather than guessing, I wanted actual data to determine when my connection was at its best and worst, and ultimately figure out the best times to play online games with the lowest latency and most stable connection.

Most speed tests only give a snapshot of a single moment. I wanted something that could collect data continuously over days and weeks, making it possible to spot patterns that aren’t obvious from occasional testing.

This was also my first project written in C++, which I'm learning. The goal was to build something that touches real systems programming, like sockets, threading, persistence, rather than just following a tutorial.

## How it's built

The backend is a single C++ process running two things simultaneously on separate threads:

1. A **scheduler thread** that runs a full test cycle every 10 minutes and writes results to SQLite
2. An **HTTP server** (serving the dashboard and a small JSON API) running on the main thread

A mutex protects the database so both threads can safely read and write without colliding.

The speed test itself works at the socket level - DNS resolution with `getaddrinfo()`, a raw TCP connection with `connect()`, a manually constructed HTTP request sent with `send()`, and the response timed with `std::chrono` while reading with `recv()`. No HTTP client library is used for the measurement itself, which was the point - to actually understand what's happening under the hood rather than calling an existing speed test API.

## Tech stack

| Layer | Technology |
|---|---|
| Core / backend | C++17 |
| Networking | BSD sockets (POSIX) |
| HTTP server | [cpp-httplib](https://github.com/yhirose/cpp-httplib) |
| Database | SQLite |
| Frontend | HTML, CSS, JavaScript |
| Styling | Tailwind CSS (CDN) |
| Charts | Chart.js (CDN) |

## Getting started

### Requirements
- macOS or Linux
- A C++17 compiler (clang++ / g++)
- SQLite3 development library (pre-installed on macOS)

### Build and run

```bash
git clone https://github.com/zudiie/network-speed-logger.git
cd network-speed-logger
g++ -std=c++17 -o speedlogger main.cpp -lsqlite3 -lpthread
./speedlogger
```

Then open `http://localhost:8080` in your browser.

To keep it running continuously and stop your Mac from sleeping while it logs:

```bash
caffeinate -i ./speedlogger
```

## A week of real data

I let this run continuously for a week to see what patterns showed up. Across roughly 1,000 individual tests:

- **Average speed:** ~70 Mbps (ranging from an 11 Mbps low to a 179 Mbps high)
- **Average latency:** ~13 ms
- **Average jitter:** ~7 ms
- **Packet loss:** effectively 0%

The clearest pattern was time of day. Early mornings (around 3–5 AM) were consistently the fastest and most stable, with jitter often under 2ms. Weekday evenings, particularly Thursday and Friday between roughly 6 PM and 9 PM, were the least stable - speed dropped and jitter spiked, which lines up exactly with when the connection had been feeling worse during gaming sessions.

## Possible extensions

- Upload speed measurement
- Email or desktop notification when speed drops below a threshold
- CSV export of historical data
- Outage detection and logging
- Running as a proper `launchd` service so it survives reboots

## License

MIT
