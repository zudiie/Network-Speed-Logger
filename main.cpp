#include <iostream>        
#include <string>          
#include <chrono>          
#include <iomanip>
#include <ctime>
#include <vector>
#include <cmath>
#include <sys/socket.h>    // core socket functions
#include <netinet/in.h>    // socket address structures
#include <arpa/inet.h>     // IP address conversion
#include <netdb.h>         // DNS resolution (getaddrinfo)
#include <unistd.h>        // close() to close the socket
#include <sqlite3.h>
#include <fcntl.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <fstream>
#include "httplib.h"

// container for the two values measure_latency() returns together
struct LatencyResult {
    double latency;  // average round-trip time in ms
    double jitter;   // average variation between consevutive pings in ms
};

// --- attempt a TCP connection with a time limit ---
// a normal connect() can block for a long time if the server doesn't respond.
// this version makes the socket non-blocking so connect() returns immediately,
// then uses select() to wait up to timeout_ms for the connection to succeed.
// returns true if connected within the time limit, false if it timed out or failed
bool connect_with_timeout(const std::string& host, int timeout_ms) {
    struct addrinfo hints{}, *res;
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    if (getaddrinfo(host.c_str(), "80", &hints, &res) != 0)
        return false;

    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) { freeaddrinfo(res); return false; }

    // set socket to non-blocking mode
    int flags = fcntl(sockfd, F_GETFL, 0);
    fcntl(sockfd, F_SETFL, flags | O_NONBLOCK);

    // connect() returns immediately in non-blocking mode
    connect(sockfd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);

    // use select() to wait up to timeout_ms for the socket to become writable,
    // which is how you know the connection actually completed
    fd_set writefds;
    FD_ZERO(&writefds);
    FD_SET(sockfd, &writefds);

    struct timeval timeout;
    timeout.tv_sec  = timeout_ms / 1000;
    timeout.tv_usec = (timeout_ms % 1000) * 1000;

    int result = select(sockfd + 1, nullptr, &writefds, nullptr, &timeout);

    close(sockfd);
    return result > 0; // result > 0 means the socket became writable = connected in time
}

// --- measure packet loss ---
// attempts 10 quick connections to 1.1.1.1, each with a 1s timeout
// counts how many fail, returns the failure rate as a percentage
double measure_packet_loss() {
    const int NUM_PROBES = 10;
    int lost = 0;

    for (int i = 0; i < NUM_PROBES; i++) {
        if (!connect_with_timeout("1.1.1.1", 1000)) // 1 second timeout
            lost++;
    }

    return (lost / (double)NUM_PROBES) * 100.0; // return as percentage
}

// --- measure latency and jitter ---
// runs 10 TCP handshakes to 1.1.1.1, timing each one
LatencyResult measure_latency() {
    const int NUM_PINGS = 10;
    std::vector<double> samples;

    for (int i = 0; i < NUM_PINGS; i++) {
        struct addrinfo hints{}, *res;
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_STREAM;

        if (getaddrinfo("1.1.1.1", "80", &hints, &res) != 0)
            continue; // skip this sample if DNS or setup fails

        int sockfd = socket(AF_INET, SOCK_STREAM, 0);
        if (sockfd < 0) { freeaddrinfo(res); continue; }

        // time just the connect() call
        auto start = std::chrono::steady_clock::now();

        if (connect(sockfd, res->ai_addr, res->ai_addrlen) < 0) {
            close(sockfd); freeaddrinfo(res); continue;
        }

        auto end = std::chrono::steady_clock::now();
        close(sockfd);
        freeaddrinfo(res);

        double ms = std::chrono::duration<double, std::milli>(end - start).count();
        samples.push_back(ms);
    }

    if (samples.empty()) return {-1.0, -1.0}; // every attempt failed

    // average latency across all successful samples
    double sum = 0;
    for (double s : samples) sum += s;
    double avg = sum / samples.size();

    // jitter = average of the absolute differences between consecutive samples
    double jitter_sum = 0;
    for (int i = 1; i < (int)samples.size(); i++)
        jitter_sum += std::abs(samples[i] - samples[i-1]);
    double jitter = jitter_sum / (samples.size() - 1);

    return {avg, jitter};
}

// --- measure download speed ---
// downloads 10MB from Clourdflare's speed test endpoint over a raw TCP socket,
// timing only the body of the response (not the HTTP headers), and returns Mbps
double run_speed_test() {
    /*
     DNS RESOLUTION:

     hints describes the kind of connection we want
     res will be filled in by getaddrinfo with the actual server address
    */
    struct addrinfo hints{}, *res;
    hints.ai_family = AF_INET;          // IPV4 address
    hints.ai_socktype = SOCK_STREAM;    // TCP

    // turn the link into an IP address
    // result gets written into res
    int status = getaddrinfo("speed.cloudflare.com", "80", &hints, &res);
    if (status != 0) {
        std::cerr << "DNS failed: " << gai_strerror(status) << "\n";
        return 1;
    }

    // creating a socket - a number that represented our end of a network connection
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0){
        std::cerr << "Failed to create socket\n";
        return 1;
    }

    // connecting
    // this is where the TCP handshake happens (SYN -> SYN-ACK -> ACK)
    // res->ai_addr is the server address that getaddrinfo filled in for us
    int conn = connect(sockfd, res->ai_addr, res->ai_addrlen);
    if (conn < 0) {
        std::cerr << "Connection failed\n";
        return 1;
    }

    // send http request
    // http is just text sent over the socket
    // \r\n is the required line ending in http
    // the blank line at the end signals that headers are finished
    // /__down?bytes=10000000 tells cloudflare to send back 10MB
    std::string request = 
        "GET /__down?bytes=10000000 HTTP/1.1\r\n"
        "Host: speed.cloudflare.com\r\n"
        "Connection: close\r\n"
        "\r\n";

    send(sockfd, request.c_str(), request.size(), 0);

    // read resposnse and time IT
    char buffer[4096];              // temp storage for each chunk we get
    std::string headers_buf;        // accumulates data until we find the end of headers
    bool headers_done = false;
    long long bytes_received = 0;

    std::chrono::time_point<std::chrono::steady_clock> start;

    // recv() gives us data in chunks - we loop until the connection closes
    while(true){
        int n = recv(sockfd, buffer, sizeof(buffer), 0);
        if (n <= 0) break; //connection closed/error

        if(!headers_done) {
            // still inside the HTTP headers, keep collecting until we find the blank line
            headers_buf.append(buffer, n);
            size_t pos = headers_buf.find("\r\n\r\n");
            if (pos != std::string::npos){
                headers_done = true;
                start = std::chrono::steady_clock::now(); // start the clock only once real data begins
                // bytes after the header end in this chunk count too
                bytes_received += headers_buf.size() - (pos + 4);
            }
        } else {
            // headers are done, everything from here is actual data
            bytes_received += n;
        }
    }

    // calculate speed
    auto end = std::chrono::steady_clock::now();
    double seconds = std::chrono::duration<double>(end-start).count();
    double mbps = (bytes_received * 8.0) / (seconds * 1e6); // bytes -> bits -> Mbps
    
    close(sockfd);
    freeaddrinfo(res);
    return mbps;
}

// --- save one test result to the database ---
// takes the four measured values, attaches a timestamp, and inserts a new row
void save_result(sqlite3* db, double mbps, double latency, double jitter, double packet_loss) {
    //get timestamp
    std::time_t now = std::time(nullptr);
    char timestamp[32];
    std::strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", std::localtime(&now));

    //insert result
    const char* insert_sql =
    "INSERT INTO results (timestamp, mbps, latency, jitter, packet_loss) VALUES (?, ?, ?, ?, ?);";

    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db, insert_sql, -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, timestamp, -1, SQLITE_STATIC);
    sqlite3_bind_double(stmt, 2, mbps);
    sqlite3_bind_double(stmt, 3, latency);
    sqlite3_bind_double(stmt, 4, jitter);
    sqlite3_bind_double(stmt, 5, packet_loss);
    sqlite3_step(stmt);         // activity executes the insert
    sqlite3_finalize(stmt);     // clean up the statement

    std::cout << "[" << timestamp << "] Speed: " << mbps << " Mbps  "
          << "Latency: " << latency << " ms  "
          << "Jitter: " << jitter << " ms  "
          << "Packet Loss: " << packet_loss << "%\n";
}

// --- background loop that runs forevers on its own thread ---
// runs a full test cycle (speed + latency/jitter + packet loss), saves the result,
// then sleeps for 10 minutes and repeats. the mutex makes sure this thread and the
// HTTP server thread never touch the database at the exact same time
void scheduler_loop(sqlite3* db, std::mutex& db_mutex) {
    while (true) {
        double mbps = run_speed_test();

        if (mbps > 0) {
            LatencyResult lr = measure_latency();
            double packet_loss = measure_packet_loss();

            std::lock_guard<std::mutex> lock(db_mutex); // lock before touching the db
            save_result(db, mbps, lr.latency, lr.jitter, packet_loss);
            //lock automatically released here when 'lock' goes out of scope
        } else {
            std::cout << "Speed test failed, skipping save\n";
        }

        // wait 10 minutes before next test
        std::this_thread::sleep_for(std::chrono::minutes(10));
    }
}

// --- build JSON for the main results table / charts ---
// returs the most recent 100 results as a JSON array newest first
// this is what dashboard.html fetches and renders into stat cards, charts and the table
std::string get_results_json(sqlite3* db) {
    const char* sql = "SELECT timestamp, mbps, latency, jitter, packet_loss FROM results ORDER BY id DESC LIMIT 100;";
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);

    std::string json = "[";
    bool first = true;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char* ts  = (const char*)sqlite3_column_text(stmt, 0);
        double mbps         = sqlite3_column_double(stmt, 1);
        double latency      = sqlite3_column_double(stmt, 2);
        double jitter       = sqlite3_column_double(stmt, 3);
        double packet_loss  = sqlite3_column_double(stmt, 4);

        if (!first) json += ",";
        json += "{\"timestamp\":\"" + std::string(ts) + "\","
            + "\"mbps\":" + std::to_string(mbps) + ","
            + "\"latency\":" + std::to_string(latency) + ","
            + "\"jitter\":" + std::to_string(jitter) + ","
            + "\"packet_loss\":" + std::to_string(packet_loss) + "}";
        first = false;
    }
    json += "]";

    sqlite3_finalize(stmt);
    return json;
}

// --- build JSON for the heatmap ---
// groups every result by day of week and hour of day, averaging the speed for each
// combination. this is what dashboard.html uses to colour each cell of the heatmap
std::string get_heatmap_json(sqlite3* db) {
    // strftime('%w') = day of week (0=Sunday, 6=Saturday)
    // strftime('%H') = hour (00-23)
    const char* sql =
        "SELECT strftime('%w', timestamp) as day, "
        "       strftime('%H', timestamp) as hour, "
        "       AVG(mbps) as avg_mbps "
        "FROM results "
        "GROUP BY day, hour;";

    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);

    std::string json = "[";
    bool first = true;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int day        = sqlite3_column_int(stmt, 0);
        int hour       = sqlite3_column_int(stmt, 1);
        double avg     = sqlite3_column_double(stmt, 2);

        if (!first) json += ",";
        json += "{\"day\":" + std::to_string(day)
              + ",\"hour\":" + std::to_string(hour)
              + ",\"mbps\":" + std::to_string(avg) + "}";
        first = false;
    }
    json += "]";

    sqlite3_finalize(stmt);
    return json;
}

int main(){
    // database setup - opens speedlog.db, creating if it doesn't already exist
    sqlite3* db;
    int rc = sqlite3_open("speedlog.db", &db);
    if (rc != SQLITE_OK) {
        std::cerr << "failed to open database: " << sqlite3_errmsg(db) << "\n";
        return 1;
    }

    // create the results table if this is the first time the app has run
    const char* create_table_sql =
        "CREATE TABLE IF NOT EXISTS results ("
        "id           INTEGER PRIMARY KEY AUTOINCREMENT,"
        "timestamp    TEXT    NOT NULL,"
        "mbps         REAL    NOT NULL,"
        "upload_mbps  REAL,"    // not measured yet, reserved for a future extension
        "latency      REAL,"
        "jitter       REAL,"
        "packet_loss  REAL"
        ");";

    sqlite3_exec(db, create_table_sql, nullptr, nullptr, nullptr);

    // mutex shared between the scheduler thread and the HTTP server thread,
    // so they never r/w the database at the same instant    
    std::mutex db_mutex;

    // start scheduler on a background thread
    std::thread scheduler(scheduler_loop, db, std::ref(db_mutex));
    scheduler.detach(); // let it run independently

    // HTTP server setup
    httplib::Server svr;

    // serves the dashboard itself - reads dashboard.html from disk and returns it
    svr.Get("/", [](const httplib::Request&, httplib::Response& res) {
        std::ifstream file("dashboard.html");
        std::string content((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
        res.set_content(content, "text/html");
    });

    // serves the raw results data as JSON, this is what the dashboard's
    // JS fetches to populate the stat cards, charts and table 
    svr.Get("/api/results", [&db, &db_mutex](const httplib::Request&, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(db_mutex);
        std::string json = get_results_json(db);
        res.set_content(json, "application/json");
    });

    // serves heatmap data as JSON, average speed grouped by day and hour
    svr.Get("/api/heatmap", [&db, &db_mutex](const httplib::Request&, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(db_mutex);
        std::string json = get_heatmap_json(db);
        res.set_content(json, "application/json");
    });

    std::cout << "Server running at http://localhost:8080\n";
    std::cout << "Speed test will run every 10 minutes\n";

    //blocks here forever, handling incoming browser requests on the main thread
    svr.listen("0.0.0.0", 8080);

    sqlite3_close(db);
}

