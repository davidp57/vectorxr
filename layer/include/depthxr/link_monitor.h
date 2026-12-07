#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "depthxr/osd_strings.h"

namespace depthxr {

class Logger;

// The On-Screen Display's LINK row: how well a Steam Link stream reaches the headset. The idea, and the log lines it
// reads, come from LinkHUD (github.com/SteamFlowYT/LinkHUD); this is a separate implementation.
//
// SteamVR's Steam Link driver writes driver_vrlink.txt in Steam's logs folder (Steam's path from
// HKCU\Software\Valve\Steam\SteamPath):
//   "SVLDataLinkUber::AddAndInitLinkTransfer 192.168.1.101 (BIND)": a PC address the stream may leave from, one per
//     adapter it binds (the PC's own address, not the headset's);
//   "Link BW: Est 232.0 Mbit/s (auto: 1)": SteamVR's estimate of the link (about every 30 s);
//   "Bad link event: d=11.2 ms 232.0 mbit/s -> 229.5 mbit/s, ping 2.2 ms, ...": a latency spike, the bitrate SteamVR
//     drops to, and the ping it sees;
//   "Active Data Links:" (SteamVR starting its links) and "SVLRoot::Shutdown()" (stopping them): nothing of before
//     holds.
// The headset's address is in remote_connections.txt, where Steam logs its Steam Link clients: their discovery
// broadcasts ("Received broadcast message from client 7726307513047197451 (frame): 192.168.1.141:27036"), the
// connections it adds ("Client 7726307513047197451 (frame) added standby direct connection 0x6a1 at
// 10.35.78.1:27036") and their going offline. The headset is the client address in the subnet of the bound adapter
// that sends the most (a client Steam connected to before one that only announced itself).
// Rate: what that adapter sends (its interface's outbound octets), in Mbit/s. Ping: ICMP echoes to the headset
// (IcmpSendEcho2, no administrator rights), four a second, over the last minute.

using LinkClock = std::chrono::steady_clock;

// The sampler thread's period: one ping each.
inline constexpr std::chrono::milliseconds kLinkSamplePeriod{250};
// A ping without its reply after this is lost.
inline constexpr std::chrono::milliseconds kLinkPingTimeout{500};
// Pings and latency spikes are counted over this window.
inline constexpr std::chrono::seconds kLinkWindow{60};
// How often the adapters are listed again and the logs checked for a new file (SteamVR renames the old one).
inline constexpr std::chrono::seconds kLinkScanPeriod{5};
// The most of a log read when it is opened: the end of a long one holds the current session.
inline constexpr std::size_t kLinkLogHistoryBytes = 1u << 20;
// Drawn in the attention colour: a ping this long or more, this share of pings lost, this many spikes a minute.
inline constexpr double kLinkPingHighMs = 20.0;
inline constexpr double kLinkLossHighPercent = 2.0;
inline constexpr std::size_t kLinkSpikesHigh = 3;

// "192.168.1.141" to a host-order address (0xC0A8018D); nullopt for anything else.
std::optional<std::uint32_t> ParseIpv4(std::string_view text);
std::string FormatIpv4(std::uint32_t address);

// driver_vrlink.txt, line by line.
class SteamLinkLog {
  public:
    struct State {
        std::vector<std::uint32_t> binds;     // PC addresses the stream may leave from, in the order bound
        std::optional<double> estimate_mbps;  // "Link BW: Est"
        std::optional<double> target_mbps;    // the newest bad link event's new bitrate
        std::optional<double> steamvr_ping_ms; // the newest bad link event's ping
    };

    // `live`: written since the log was opened, so a latency spike counts in the window; lines read from the log's
    // history only set the state.
    void Line(std::string_view line, LinkClock::time_point now, bool live);
    [[nodiscard]] const State& Current() const { return state_; }
    // The live latency spikes over kLinkWindow before `now`.
    [[nodiscard]] std::size_t Spikes(LinkClock::time_point now);
    void Reset();

  private:
    State state_;
    std::deque<LinkClock::time_point> spikes_;
};

// remote_connections.txt, line by line: the addresses Steam Link clients announce, and which went offline.
class SteamLinkClients {
  public:
    void Line(std::string_view line);
    // The most recently announced address of a client still online in `network`/`prefix` (0-32 bits).
    [[nodiscard]] std::optional<std::uint32_t> AddressIn(std::uint32_t network, std::uint8_t prefix) const;
    void Reset();

  private:
    struct Seen {
        std::string client;
        std::uint64_t order{0};
        bool connected{false}; // Steam added a connection to it
    };
    std::map<std::uint32_t, Seen> addresses_;
    std::uint64_t next_{0};
};

// Pings over kLinkWindow.
class LinkPingWindow {
  public:
    struct Stats {
        std::size_t sent{0}, lost{0};
        std::optional<double> last_ms;  // the newest reply (nullopt: the newest ping was lost)
        std::optional<double> mean_ms, worst_ms;
        std::optional<double> jitter_ms; // the mean difference between consecutive replies
        [[nodiscard]] double LossPercent() const {
            return sent ? 100.0 * static_cast<double>(lost) / static_cast<double>(sent) : 0.0;
        }
    };

    // `round_trip_ms`: nullopt for a lost ping.
    void Add(LinkClock::time_point at, std::optional<double> round_trip_ms);
    [[nodiscard]] Stats Take(LinkClock::time_point now);
    void Reset() { samples_.clear(); }

  private:
    std::deque<std::pair<LinkClock::time_point, std::optional<double>>> samples_;
};

// Mbit/s from an octet counter's two readings `seconds` apart; nullopt when the counter went back (reset).
std::optional<double> LinkRateMbps(std::uint64_t before, std::uint64_t after, double seconds);

enum class LinkKind : std::uint8_t { kUnknown, kWifi, kEthernet, kUsb };
// From the adapter's interface type (IANA ifType: 71 is 802.11, 6 Ethernet) and its description: a headset on a USB
// cable shows as a USB network (NCM, RNDIS) adapter.
LinkKind ClassifyLinkAdapter(std::uint32_t if_type, std::string_view description);
const char* ToString(LinkKind kind); // "Wi-Fi", "Ethernet", "USB", "" for unknown

struct LinkReading {
    bool active{false};           // SteamVR's Steam Link driver has a link up
    LinkKind kind{LinkKind::kUnknown};
    std::string adapter;          // the sending adapter's description
    std::optional<std::uint32_t> headset;
    std::optional<double> send_mbps;
    LinkPingWindow::Stats ping;
    std::optional<double> estimate_mbps, target_mbps, steamvr_ping_ms;
    std::size_t spikes{0};
};

// The OSD's text for a reading. Expanded: three cells (a headline over a detail line) beside the link's kind under the
// row's label. Compact: the three headlines in one line. "--" without a link.
struct LinkOsdText {
    bool linked{false}; // a link is up: the cells hold figures, else ping_detail says why not
    std::string kind;
    std::string ping, ping_detail;
    std::string rate, rate_detail;
    std::string loss, loss_detail;
    bool ping_high{false}, loss_high{false}, spikes_high{false};
    std::string compact;
};
LinkOsdText DescribeLink(const LinkReading& reading, OsdLanguage language = OsdLanguage::En);

// The sampler: a thread that samples at kLinkSamplePeriod while the OSD shows the row, never on a frame thread.
// iphlpapi.dll is loaded from System32 on that thread when the row is first shown, so the layer's imports do not
// change.
class LinkMonitor {
  public:
    LinkMonitor() = default;
    ~LinkMonitor();
    LinkMonitor(const LinkMonitor&) = delete;
    LinkMonitor& operator=(const LinkMonitor&) = delete;

    void SetLogger(Logger* logger);
    // For tests: the folder read instead of Steam's logs folder. Before the thread starts.
    void SetLogsFolder(std::filesystem::path folder);
    // Samples only while wanted; the thread starts the first time. Never waits.
    void SetWanted(bool wanted);
    // Stops and joins the thread (at most one ping slice, 50 ms).
    void Stop();
    [[nodiscard]] LinkReading Reading() const;

  private:
    void Run();

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool wanted_{false};
    bool stop_{false};
    bool start_failed_{false};
    Logger* logger_{nullptr};
    std::filesystem::path logs_folder_;
    LinkReading reading_;
    std::thread thread_;
};

} // namespace depthxr
