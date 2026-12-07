#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2ipdef.h>
#include <windows.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <netioapi.h>

#include "depthxr/link_monitor.h"
#include "depthxr/logger.h"
#include "depthxr/process_exit.h"

#include <array>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>

// LinkMonitor's sampler thread (link_monitor.h). iphlpapi.dll is loaded from System32 on that thread when the row is
// first shown, so a layer whose row is never shown does not load it, and its imports do not change. It is never
// unloaded.

namespace depthxr {
namespace {

std::string Narrow(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
                                         nullptr);
    std::string out(static_cast<std::size_t>(std::max(size, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

// Steam's logs folder from HKCU\Software\Valve\Steam\SteamPath; empty without Steam.
std::filesystem::path SteamLogsFolder() {
    wchar_t buffer[MAX_PATH]{};
    DWORD bytes = sizeof(buffer);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, buffer,
                     &bytes) != ERROR_SUCCESS ||
        !buffer[0]) {
        return {};
    }
    return std::filesystem::path(buffer) / L"logs";
}

// A log followed from its end. A file replaced at its path (SteamVR renames the old one to *.previous.txt and starts
// a new one) or cut shorter is read again from its start.
class LogTail {
  public:
    using LineSink = std::function<void(std::string_view line, bool live)>;

    ~LogTail() { Close(); }

    void SetPath(std::filesystem::path path) {
        if (path != path_) {
            Close();
            path_ = std::move(path);
        }
    }

    // Reads what was appended; the first read of a file passes its last kLinkLogHistoryBytes as history (not live),
    // a file that replaced one already followed is all live. `check`: also whether the path names another file now.
    // False while the file cannot be opened.
    bool Poll(const LineSink& sink, bool check) {
        if (path_.empty()) {
            return false;
        }
        if (handle_ != INVALID_HANDLE_VALUE && check && Replaced()) {
            Close();
            replaced_ = true;
        }
        if (handle_ == INVALID_HANDLE_VALUE && !Open()) {
            return false;
        }
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(handle_, &size)) {
            Close();
            return false;
        }
        if (static_cast<std::uint64_t>(size.QuadPart) < offset_) {
            // Cut shorter: read it again.
            offset_ = 0;
            partial_.clear();
            live_ = true;
        }
        if (catch_up_) {
            // What was appended while nobody read is history.
            live_ = false;
            catch_up_ = false;
        }
        std::array<char, 64 * 1024> buffer;
        while (offset_ < static_cast<std::uint64_t>(size.QuadPart)) {
            OVERLAPPED at{};
            at.Offset = static_cast<DWORD>(offset_ & 0xffffffffull);
            at.OffsetHigh = static_cast<DWORD>(offset_ >> 32);
            DWORD read = 0;
            if (!ReadFile(handle_, buffer.data(), static_cast<DWORD>(buffer.size()), &read, &at) || !read) {
                break;
            }
            offset_ += read;
            Split(std::string_view(buffer.data(), read), sink);
        }
        live_ = true; // everything appended from here on
        return true;
    }

    // The next read passes what was appended since the last one as history: the row was away meanwhile.
    void CatchUp() { catch_up_ = true; }

    void Close() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
        handle_ = INVALID_HANDLE_VALUE;
        partial_.clear();
        offset_ = 0;
    }

  private:
    static constexpr DWORD kShare = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

    bool Open() {
        handle_ = CreateFileW(path_.c_str(), GENERIC_READ, kShare, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            return false;
        }
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle_, &info)) {
            Close();
            return false;
        }
        identity_ = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow};
        const std::uint64_t size = static_cast<std::uint64_t>(info.nFileSizeHigh) << 32 | info.nFileSizeLow;
        // A file that replaced the one followed is new since: every line is live. The first file's history starts
        // at a line within its last kLinkLogHistoryBytes.
        live_ = replaced_;
        offset_ = !replaced_ && size > kLinkLogHistoryBytes ? size - kLinkLogHistoryBytes : 0;
        skip_partial_ = offset_ > 0;
        partial_.clear();
        return true;
    }

    // Whether the path names another file than the one open.
    bool Replaced() const {
        const HANDLE probe = CreateFileW(path_.c_str(), FILE_READ_ATTRIBUTES, kShare, nullptr, OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL, nullptr);
        if (probe == INVALID_HANDLE_VALUE) {
            return false; // renamed away and not yet replaced: keep reading the old one
        }
        BY_HANDLE_FILE_INFORMATION info{};
        const bool read = GetFileInformationByHandle(probe, &info);
        CloseHandle(probe);
        return read && std::array<DWORD, 3>{info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow} !=
                           identity_;
    }

    void Split(std::string_view data, const LineSink& sink) {
        while (!data.empty()) {
            const std::size_t end = data.find('\n');
            if (end == std::string_view::npos) {
                partial_.append(data);
                return;
            }
            partial_.append(data.substr(0, end));
            data.remove_prefix(end + 1);
            if (!partial_.empty() && partial_.back() == '\r') {
                partial_.pop_back();
            }
            if (!skip_partial_) {
                sink(partial_, live_);
            }
            skip_partial_ = false;
            partial_.clear();
        }
    }

    std::filesystem::path path_;
    HANDLE handle_{INVALID_HANDLE_VALUE};
    std::array<DWORD, 3> identity_{};
    std::uint64_t offset_{0};
    std::string partial_;
    bool live_{false};
    bool replaced_{false};
    bool skip_partial_{false}; // history starting mid-file: its first line is cut
    bool catch_up_{false};
};

// The iphlpapi.dll functions the sampler uses.
struct IpHelper {
    decltype(&GetUnicastIpAddressTable) unicast_table{};
    decltype(&GetIfEntry2) if_entry{};
    decltype(&FreeMibTable) free_table{};
    decltype(&IcmpCreateFile) icmp_create{};
    decltype(&IcmpSendEcho2) icmp_send{};
    decltype(&IcmpParseReplies) icmp_parse{};
    decltype(&IcmpCloseHandle) icmp_close{};

    bool Load(std::string& error) {
        static const HMODULE module = LoadLibraryExW(L"iphlpapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            error = "iphlpapi.dll did not load (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        const auto get = [](auto& target, const char* name) {
            target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(GetProcAddress(module, name));
            return target != nullptr;
        };
        if (!get(unicast_table, "GetUnicastIpAddressTable") || !get(if_entry, "GetIfEntry2") ||
            !get(free_table, "FreeMibTable") || !get(icmp_create, "IcmpCreateFile") ||
            !get(icmp_send, "IcmpSendEcho2") || !get(icmp_parse, "IcmpParseReplies") ||
            !get(icmp_close, "IcmpCloseHandle")) {
            error = "iphlpapi.dll lacks the functions needed";
            return false;
        }
        return true;
    }
};

// A local IPv4 address and its interface.
struct LocalAddress {
    std::uint32_t address{0};
    std::uint8_t prefix{0};
    NET_IFINDEX index{0};
};

std::vector<LocalAddress> LocalAddresses(const IpHelper& ip) {
    std::vector<LocalAddress> addresses;
    PMIB_UNICASTIPADDRESS_TABLE table = nullptr;
    if (ip.unicast_table(AF_INET, &table) != NO_ERROR || !table) {
        return addresses;
    }
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_UNICASTIPADDRESS_ROW& row = table->Table[i];
        addresses.push_back(
            {_byteswap_ulong(row.Address.Ipv4.sin_addr.s_addr), row.OnLinkPrefixLength, row.InterfaceIndex});
    }
    ip.free_table(table);
    return addresses;
}

// One ICMP echo at a time, waited for in slices so a stop is never held up by a ping.
class Pinger {
  public:
    ~Pinger() {
        if (pending_) {
            // A reply may still be written into the buffer: it and the event stay allocated.
            (void)buffer_.release();
            return;
        }
        if (event_) {
            CloseHandle(event_);
        }
        if (handle_ != INVALID_HANDLE_VALUE && ip_) {
            ip_->icmp_close(handle_);
        }
    }

    bool Open(const IpHelper& ip) {
        ip_ = &ip;
        handle_ = ip.icmp_create();
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        buffer_ = std::make_unique<std::array<std::uint8_t, kBufferSize>>();
        return handle_ != INVALID_HANDLE_VALUE && event_;
    }

    // The round trip in milliseconds, or nullopt when lost. Gives up (nullopt, `stopped`) when `stop` turns true.
    std::optional<double> Ping(std::uint32_t address, const std::function<bool()>& stop, bool& stopped) {
        stopped = false;
        if (pending_) {
            // A ping given up when the row went away may still complete into this buffer and event.
            Abandon();
        }
        if (!event_) {
            return std::nullopt; // no event to wait on: IcmpSendEcho2 would block
        }
        static constexpr char kPayload[] = "VectorXR link ping 32 bytes....";
        const auto start = LinkClock::now();
        ResetEvent(event_);
        const DWORD sent = ip_->icmp_send(handle_, event_, nullptr, nullptr, _byteswap_ulong(address),
                                          const_cast<char*>(kPayload), sizeof(kPayload) - 1, nullptr,
                                          buffer_->data(), kBufferSize,
                                          static_cast<DWORD>(kLinkPingTimeout.count()));
        if (sent == 0 && GetLastError() != ERROR_IO_PENDING) {
            return std::nullopt;
        }
        pending_ = sent == 0;
        while (pending_) {
            const DWORD wait = WaitForSingleObject(event_, 50);
            if (wait == WAIT_OBJECT_0) {
                pending_ = false;
            } else if (stop()) {
                stopped = true;
                return std::nullopt;
            } else if (LinkClock::now() - start > kLinkPingTimeout * 2) {
                // The stack never completed it: its buffer and event are left to it, the next ping gets new ones.
                Abandon();
                return std::nullopt;
            }
        }
        const double elapsed = std::chrono::duration<double, std::milli>(LinkClock::now() - start).count();
        if (ip_->icmp_parse(buffer_->data(), kBufferSize) == 0) {
            return std::nullopt;
        }
        const auto* reply = reinterpret_cast<const ICMP_ECHO_REPLY*>(buffer_->data());
        if (reply->Status != IP_SUCCESS) {
            return std::nullopt;
        }
        // The reply's own time is in whole milliseconds; the wait measured gives a fraction, and is kept unless the
        // thread woke late.
        return std::min(elapsed, static_cast<double>(reply->RoundTripTime) + 1.0);
    }

  private:
    void Abandon() {
        (void)buffer_.release();
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        buffer_ = std::make_unique<std::array<std::uint8_t, kBufferSize>>();
        pending_ = false;
    }

    // A reply, its data (at most 64 bytes), an ICMP error's 8 and room for the IO_STATUS_BLOCK the docs ask for.
    static constexpr std::size_t kBufferSize = sizeof(ICMP_ECHO_REPLY) + 64 + 8 + 32;
    const IpHelper* ip_{nullptr};
    HANDLE handle_{INVALID_HANDLE_VALUE};
    HANDLE event_{nullptr};
    std::unique_ptr<std::array<std::uint8_t, kBufferSize>> buffer_;
    bool pending_{false};
};

} // namespace

LinkMonitor::~LinkMonitor() {
    // At a process exit the sampler thread is already gone (process_exit.h): nothing to stop or join.
    if (ProcessExiting()) {
        if (thread_.joinable()) {
            thread_.detach();
        }
        return;
    }
    Stop();
}

void LinkMonitor::SetLogger(Logger* logger) {
    std::scoped_lock lock(mutex_);
    logger_ = logger;
}

void LinkMonitor::SetLogsFolder(std::filesystem::path folder) {
    std::scoped_lock lock(mutex_);
    logs_folder_ = std::move(folder);
}

void LinkMonitor::SetWanted(bool wanted) {
    std::scoped_lock lock(mutex_);
    wanted_ = wanted;
    if (wanted && !thread_.joinable() && !start_failed_) {
        try {
            stop_ = false;
            thread_ = std::thread([this] { Run(); });
        } catch (...) {
            start_failed_ = true;
            if (logger_) {
                logger_->Error("Link: the sampler thread could not start; the OSD's LINK row shows no link.");
            }
        }
    }
    cv_.notify_all();
}

void LinkMonitor::Stop() {
    std::thread thread;
    {
        std::scoped_lock lock(mutex_);
        stop_ = true;
        wanted_ = false;
        thread = std::move(thread_);
    }
    cv_.notify_all();
    if (thread.joinable()) {
        thread.join();
    }
    std::scoped_lock lock(mutex_);
    stop_ = false;
    reading_ = {};
}

LinkReading LinkMonitor::Reading() const {
    std::scoped_lock lock(mutex_);
    return reading_;
}

void LinkMonitor::Run() {
    SetThreadDescription(GetCurrentThread(), L"VectorXR link sampler");
    Logger* logger = nullptr;
    std::filesystem::path logs;
    {
        std::scoped_lock lock(mutex_);
        logger = logger_;
        logs = logs_folder_;
    }
    const auto log = [logger](const std::string& line) {
        if (logger) {
            logger->Info(line);
        }
    };
    IpHelper ip;
    std::string error;
    const bool network = ip.Load(error);
    if (!network) {
        log("Link: " + error + "; the LINK row shows SteamVR's figures only.");
    }
    Pinger pinger;
    const bool can_ping = network && pinger.Open(ip);
    if (network && !can_ping) {
        log("Link: ICMP echo is unavailable; the LINK row shows no ping.");
    }
    if (logs.empty()) {
        logs = SteamLogsFolder();
    }
    if (logs.empty()) {
        log("Link: Steam's path is not in the registry; the LINK row shows no link.");
    }
    LogTail link_log, clients_log;
    if (!logs.empty()) {
        link_log.SetPath(logs / L"driver_vrlink.txt");
        clients_log.SetPath(logs / L"remote_connections.txt");
    }
    SteamLinkLog parser;
    SteamLinkClients clients;
    LinkPingWindow pings;
    std::vector<LocalAddress> addresses;
    // The sending adapter: its interface's octets sent at the last sample.
    std::map<NET_IFINDEX, std::pair<std::uint64_t, LinkClock::time_point>> sent;
    NET_IFINDEX active_index = 0;
    LinkReading reading;
    std::optional<std::uint32_t> headset;
    std::string logged_state;
    LinkClock::time_point next_scan{};
    LinkClock::time_point next = LinkClock::now();
    const auto stopping = [this] {
        std::scoped_lock lock(mutex_);
        return stop_ || !wanted_;
    };
    for (;;) {
        {
            std::unique_lock lock(mutex_);
            cv_.wait_until(lock, next, [this] { return stop_; });
            if (stop_) {
                break;
            }
            if (!wanted_) {
                reading_ = {};
                cv_.wait(lock, [this] { return stop_ || wanted_; });
                if (stop_) {
                    break;
                }
                // What came while the row was away is history now.
                lock.unlock();
                link_log.CatchUp();
                clients_log.CatchUp();
                pings.Reset();
                sent.clear();
                next = LinkClock::now();
                continue;
            }
        }
        const LinkClock::time_point now = LinkClock::now();
        try {
            const bool scan = now >= next_scan;
            if (scan) {
                next_scan = now + kLinkScanPeriod;
                if (network) {
                    addresses = LocalAddresses(ip);
                }
            }
            const bool have_log = link_log.Poll(
                [&](std::string_view line, bool live) { parser.Line(line, now, live); }, scan);
            clients_log.Poll([&](std::string_view line, bool) { clients.Line(line); }, scan);
            const SteamLinkLog::State& state = parser.Current();
            reading = {};
            reading.active = have_log && !state.binds.empty();
            reading.estimate_mbps = state.estimate_mbps;
            reading.target_mbps = state.target_mbps;
            reading.steamvr_ping_ms = state.steamvr_ping_ms;
            reading.spikes = parser.Spikes(now);
            if (reading.active && network) {
                // The adapters SteamVR bound; the one that sends the most carries the stream.
                std::optional<double> best;
                const LocalAddress* best_address = nullptr;
                std::string best_description;
                std::uint32_t best_type = 0;
                for (const std::uint32_t bind : state.binds) {
                    const auto local = std::find_if(addresses.begin(), addresses.end(),
                                                    [&](const LocalAddress& a) { return a.address == bind; });
                    if (local == addresses.end()) {
                        continue;
                    }
                    MIB_IF_ROW2 row{};
                    row.InterfaceIndex = local->index;
                    if (ip.if_entry(&row) != NO_ERROR) {
                        continue;
                    }
                    std::optional<double> rate;
                    if (const auto it = sent.find(local->index); it != sent.end()) {
                        rate = LinkRateMbps(it->second.first, row.OutOctets,
                                            std::chrono::duration<double>(now - it->second.second).count());
                    }
                    sent[local->index] = {row.OutOctets, now};
                    if (!best_address || rate.value_or(0.0) > best.value_or(0.0)) {
                        best = rate;
                        best_address = &*local;
                        best_description = Narrow(row.Description);
                        best_type = row.Type;
                    }
                }
                if (best_address) {
                    reading.send_mbps = best;
                    reading.adapter = best_description;
                    reading.kind = ClassifyLinkAdapter(best_type, best_description);
                    if (best_address->index != active_index) {
                        active_index = best_address->index;
                        pings.Reset();
                    }
                    const auto address = clients.AddressIn(best_address->address, best_address->prefix);
                    if (address != headset) {
                        headset = address;
                        pings.Reset();
                    }
                    reading.headset = headset;
                }
            }
            if (!reading.active) {
                headset.reset();
                active_index = 0;
            }
            if (reading.headset && can_ping) {
                bool stopped = false;
                const auto round_trip = pinger.Ping(*reading.headset, stopping, stopped);
                if (stopped) {
                    continue;
                }
                pings.Add(now, round_trip);
            }
            reading.ping = pings.Take(LinkClock::now());
            const std::string logged = !have_log ? "no Steam Link log" :
                                       !reading.active ? "no link" :
                                       "via " + (reading.adapter.empty() ? std::string("an unknown adapter")
                                                                         : reading.adapter) +
                                           ", headset " +
                                           (reading.headset ? FormatIpv4(*reading.headset) : std::string("not found"));
            if (logged != logged_state) {
                logged_state = logged;
                log("Link: " + logged + ".");
            }
            std::scoped_lock lock(mutex_);
            reading_ = reading;
        } catch (const std::exception&) {
            // A sample that failed (out of memory) is skipped; the next is tried as usual.
        }
        next += kLinkSamplePeriod;
        if (const auto after = LinkClock::now(); next <= after) {
            next = after + kLinkSamplePeriod;
        }
    }
}

} // namespace depthxr
