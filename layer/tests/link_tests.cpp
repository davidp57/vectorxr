#include "depthxr/link_monitor.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

using namespace depthxr;
using namespace std::chrono_literals;

namespace {

void Expect(bool value, const std::string& message) {
    if (!value) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

bool Near(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; }

bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// Lines as SteamVR 2.19's driver_vrlink.txt and Steam's remote_connections.txt write them.
constexpr const char* kStart =
    "Sun Dec 06 2026 21:10:08.740 [Info] - Active Data Links: m_pLink:0000021A06994010 pTcpLink:0000000000000000";
constexpr const char* kBindLan = "Sun Dec 06 2026 21:10:08.746 [Info] - SVLDataLinkUber::AddAndInitLinkTransfer "
                                 "192.168.1.101 (BIND)";
constexpr const char* kBindDongle = "Sun Dec 06 2026 21:10:08.750 [Info] - SVLDataLinkUber::AddAndInitLinkTransfer "
                                    "10.35.78.26 (BIND)";
constexpr const char* kEstimate = "Sun Dec 06 2026 23:18:11.334 [Info] - Link BW: Est 232.0 Mbit/s (auto: 1)";
constexpr const char* kSpike = "Sun Dec 06 2026 23:18:55.799 [Info] - Bad link event: d=24.4 ms 231.7 mbit/s -> "
                               "229.6 mbit/s, ping 2.3 ms, holdoff 1, auto 1";
constexpr const char* kShutdown = "Sun Dec 06 2026 23:23:52.372 [Info] - SVLRoot::Shutdown() start";

void TestIpv4() {
    Expect(ParseIpv4("192.168.1.141") == 0xC0A8018Du, "a dotted address was not read");
    Expect(ParseIpv4("0.0.0.0") == 0u && ParseIpv4("255.255.255.255") == 0xFFFFFFFFu, "the bounds were not read");
    for (const char* bad : {"", "1.2.3", "1.2.3.4.5", "256.1.1.1", "1..2.3", "1.2.3.4 ", "7726307513047197451",
                            "0001.2.3.4", "a.b.c.d"}) {
        Expect(!ParseIpv4(bad), std::string("not an address, but read as one: ") + bad);
    }
    Expect(FormatIpv4(0xC0A8018Du) == "192.168.1.141", "an address was not written dotted");
}

void TestLog() {
    const auto t0 = LinkClock::now();
    SteamLinkLog log;
    for (const char* line : {kStart, kBindLan, kBindDongle, kBindLan, kEstimate}) log.Line(line, t0, false);
    Expect(log.Current().binds.size() == 2 && log.Current().binds[0] == 0xC0A80165u &&
               log.Current().binds[1] == 0x0A234E1Au,
           "the bound addresses were not kept once each, in order");
    Expect(log.Current().estimate_mbps && Near(*log.Current().estimate_mbps, 232.0, 1e-9), "no link estimate");
    // A spike in the log's history sets the figures but is not counted: it is not from the last minute.
    log.Line(kSpike, t0, false);
    Expect(log.Current().target_mbps && Near(*log.Current().target_mbps, 229.6, 1e-9), "no bitrate target");
    Expect(log.Current().steamvr_ping_ms && Near(*log.Current().steamvr_ping_ms, 2.3, 1e-9), "no SteamVR ping");
    Expect(log.Spikes(t0) == 0, "a spike from the log's history was counted");
    // Live spikes count for a minute.
    log.Line(kSpike, t0 + 1s, true);
    log.Line(kSpike, t0 + 30s, true);
    Expect(log.Spikes(t0 + 31s) == 2, "live spikes were not counted");
    Expect(log.Spikes(t0 + 62s) == 1, "a spike older than a minute was still counted");
    // A link estimate that does not parse keeps the last.
    log.Line("Link BW: Est nan Mbit/s", t0, true);
    Expect(log.Current().estimate_mbps && Near(*log.Current().estimate_mbps, 232.0, 1e-9), "a bad estimate was taken");
    // SteamVR stopping its links: nothing of before holds.
    log.Line(kShutdown, t0 + 63s, true);
    Expect(log.Current().binds.empty() && !log.Current().estimate_mbps && !log.Current().target_mbps &&
               log.Spikes(t0 + 63s) == 0,
           "SteamVR's shutdown did not clear the link");
    log.Line(kBindLan, t0, true);
    log.Line(kStart, t0, true);
    Expect(log.Current().binds.empty(), "SteamVR starting its links did not clear the old ones");
}

void TestClients() {
    SteamLinkClients clients;
    const std::uint32_t lan = 0xC0A80165u;   // 192.168.1.101/24, the PC on the LAN
    const std::uint32_t dongle = 0x0A234E1Au; // 10.35.78.26/24, the PC on the headset's dongle
    Expect(!clients.AddressIn(lan, 24), "a client was found in an empty list");
    clients.Line("[2026-11-26 19:26:14] Received broadcast message from client 14175972217264298976 (steamdeck): "
                 "192.168.1.200:27036");
    clients.Line("[2026-12-06 21:09:47] Received broadcast message from client 7726307513047197451 (frame): "
                 "10.35.78.1:27036");
    clients.Line("[2026-12-06 21:09:50] Received broadcast message from client 7726307513047197451 (frame): "
                 "192.168.1.141:27036");
    // The client name over USB is not an address.
    clients.Line("[2026-12-06 21:10:11] Received broadcast message from client 7726307513047197451 (frame): "
                 "7726307513047197451:27036");
    Expect(clients.AddressIn(dongle, 24) == 0x0A234E01u, "the headset was not found on the dongle's subnet");
    Expect(clients.AddressIn(lan, 24) == 0xC0A8018Du, "the newest client on the LAN was not taken");
    Expect(!clients.AddressIn(0xAC155001u, 24), "a client was found on a subnet with none");
    // A client Steam connected to comes before a newer one that only announced itself.
    clients.Line("[2026-12-06 21:09:54] Client 7726307513047197451 (frame) added standby direct connection 0x6a1 at "
                 "192.168.1.141:27036");
    clients.Line("[2026-12-06 21:12:00] Received broadcast message from client 14175972217264298976 (steamdeck): "
                 "192.168.1.200:27036");
    Expect(clients.AddressIn(lan, 24) == 0xC0A8018Du, "an announcing client won over the connected headset");
    // The connected client broadcasting again stays connected.
    clients.Line("[2026-12-06 21:12:05] Received broadcast message from client 7726307513047197451 (frame): "
                 "192.168.1.141:27036");
    Expect(clients.AddressIn(lan, 24) == 0xC0A8018Du, "a broadcast undid the headset's connection");
    // Going offline takes all of a client's addresses.
    clients.Line("[2026-12-06 23:23:21] Received offline message from client 7726307513047197451 at "
                 "192.168.1.141:27036");
    Expect(clients.AddressIn(lan, 24) == 0xC0A801C8u, "an offline client was still taken");
    Expect(!clients.AddressIn(dongle, 24), "an offline client's other address was still taken");
    // Prefixes 0 and 32.
    Expect(clients.AddressIn(0, 0) == 0xC0A801C8u, "a /0 prefix did not match everything");
    Expect(clients.AddressIn(0xC0A801C8u, 32) == 0xC0A801C8u && !clients.AddressIn(lan, 32),
           "a /32 prefix did not match one address");
    clients.Reset();
    Expect(!clients.AddressIn(0, 0), "a reset kept clients");
}

void TestPings() {
    const auto t0 = LinkClock::now();
    LinkPingWindow window;
    Expect(window.Take(t0).sent == 0 && !window.Take(t0).mean_ms, "an empty window had pings");
    window.Add(t0, 2.0);
    window.Add(t0 + 250ms, 4.0);
    window.Add(t0 + 500ms, std::nullopt);
    window.Add(t0 + 750ms, 3.0);
    auto stats = window.Take(t0 + 1s);
    Expect(stats.sent == 4 && stats.lost == 1 && Near(stats.LossPercent(), 25.0, 1e-9), "losses were not counted");
    Expect(stats.mean_ms && Near(*stats.mean_ms, 3.0, 1e-9), "the mean was not of the replies only");
    Expect(stats.worst_ms && Near(*stats.worst_ms, 4.0, 1e-9), "the worst ping was wrong");
    // Jitter: |4-2| and |3-4| between consecutive replies, a loss in between skipped.
    Expect(stats.jitter_ms && Near(*stats.jitter_ms, 1.5, 1e-9), "the jitter was wrong");
    Expect(stats.last_ms && Near(*stats.last_ms, 3.0, 1e-9), "the last ping was wrong");
    window.Add(t0 + 1s, std::nullopt);
    Expect(!window.Take(t0 + 1s).last_ms, "the newest ping lost still showed the one before");
    // Pings older than the window go.
    stats = window.Take(t0 + 60s + 600ms);
    Expect(stats.sent == 2 && stats.lost == 1 && stats.mean_ms && Near(*stats.mean_ms, 3.0, 1e-9) && !stats.jitter_ms,
           "pings older than a minute were kept");
    Expect(window.Take(t0 + 2min).sent == 0, "the window did not empty");
}

void TestRateAndKind() {
    Expect(LinkRateMbps(0, 25'000'000, 1.0) && Near(*LinkRateMbps(0, 25'000'000, 1.0), 200.0, 1e-9),
           "25 MB in a second is not 200 Mbit/s");
    Expect(LinkRateMbps(1'000, 1'000, 0.25) == 0.0, "no octets is not 0 Mbit/s");
    Expect(!LinkRateMbps(2'000, 1'000, 0.25), "a counter that went back gave a rate");
    Expect(!LinkRateMbps(0, 1'000, 0.0), "no time gave a rate");
    Expect(ClassifyLinkAdapter(71, "MediaTek Wi-Fi 6E MT7922 (RZ616) 160MHz Wireless LAN Card") == LinkKind::kWifi,
           "an 802.11 adapter is not Wi-Fi");
    Expect(ClassifyLinkAdapter(6, "Intel(R) Ethernet Controller (3) I225-V") == LinkKind::kEthernet,
           "an Ethernet adapter is not Ethernet");
    Expect(ClassifyLinkAdapter(6, "UsbNcm Host Device") == LinkKind::kUsb, "a USB NCM adapter is not USB");
    Expect(ClassifyLinkAdapter(6, "Remote NDIS based Internet Sharing Device") == LinkKind::kUsb,
           "an RNDIS adapter is not USB");
    Expect(ClassifyLinkAdapter(53, "Hyper-V Virtual Ethernet Adapter") == LinkKind::kUnknown,
           "a virtual adapter was given a kind");
    Expect(std::string(ToString(LinkKind::kUnknown)).empty(), "an unknown kind has a name");
}

void TestText() {
    // No link: dashes, and why.
    LinkReading reading;
    LinkOsdText text = DescribeLink(reading);
    Expect(text.ping == "--" && text.rate == "--" && text.loss == "--", "no link did not show dashes");
    Expect(text.ping_detail == "no Steam Link" && text.compact == "no Steam Link", "no link did not say so");
    // A link without the headset's address: the rate and SteamVR's figures, no ping.
    reading.active = true;
    reading.kind = LinkKind::kWifi;
    reading.send_mbps = 182.4;
    reading.estimate_mbps = 232.0;
    text = DescribeLink(reading);
    Expect(text.kind == "Wi-Fi" && text.ping == "--" && text.ping_detail == "headset not found",
           "a link without the headset did not say so");
    Expect(text.rate == "182 Mbps" && text.rate_detail == "est. 232", "the rate was not shown: " + text.rate_detail);
    Expect(text.loss == "--" && text.loss_detail == "0 spikes", "the loss cell was wrong: " + text.loss_detail);
    // The headset answering.
    reading.headset = 0x0A234E01u;
    reading.target_mbps = 229.6;
    reading.spikes = 3;
    reading.ping.sent = 200;
    reading.ping.lost = 5;
    reading.ping.last_ms = 4.25;
    reading.ping.mean_ms = 3.1;
    reading.ping.worst_ms = 18.0;
    reading.ping.jitter_ms = 1.24;
    text = DescribeLink(reading);
    Expect(text.ping == "4.2 ms" && !text.ping_high, "the ping was wrong: " + text.ping);
    Expect(text.ping_detail == "avg 3.1 \xC2\xB7 max 18", "the ping's detail was wrong: " + text.ping_detail);
    Expect(text.rate_detail == "target 230 \xC2\xB7 est. 232", "SteamVR's figures were wrong: " + text.rate_detail);
    Expect(text.loss == "2.5% lost" && text.loss_high, "the loss was wrong: " + text.loss);
    Expect(text.loss_detail == "jitter 1.2 \xC2\xB7 3 spikes" && text.spikes_high,
           "the loss's detail was wrong: " + text.loss_detail);
    Expect(text.compact == "4.2 ms  /  182 Mbps  /  2.5% lost", "the compact line was wrong: " + text.compact);
    // Over 99 spikes a minute: "99+", so the cell keeps its width.
    reading.spikes = 120;
    Expect(DescribeLink(reading).loss_detail == "jitter 1.2 \xC2\xB7 99+ spikes", "many spikes were not capped");
    reading.spikes = 3;
    // A slow ping, and the newest ping lost.
    reading.ping.last_ms = 25.0;
    Expect(DescribeLink(reading).ping == "25 ms" && DescribeLink(reading).ping_high, "a slow ping was not flagged");
    reading.ping.last_ms.reset();
    Expect(DescribeLink(reading).ping == "--", "a lost newest ping showed a value");
    // Every ping lost.
    reading.ping = {};
    reading.ping.sent = 8;
    reading.ping.lost = 8;
    text = DescribeLink(reading);
    Expect(text.ping_detail == "no reply" && text.loss == "100% lost", "a silent headset was not shown");
    // Another language.
    Expect(DescribeLink(reading, OsdLanguage::Fr).ping_detail == "pas de r\xC3\xA9ponse", "French was not used");
}

void Append(const std::filesystem::path& file, const std::string& lines) {
    std::ofstream out(file, std::ios::binary | std::ios::app);
    out << lines;
}

// Waits up to `limit` for the sampler's reading to pass `check`.
template <typename Check>
LinkReading WaitFor(const LinkMonitor& monitor, Check check, std::chrono::milliseconds limit = 3s) {
    const auto end = LinkClock::now() + limit;
    LinkReading reading = monitor.Reading();
    while (!check(reading) && LinkClock::now() < end) {
        std::this_thread::sleep_for(50ms);
        reading = monitor.Reading();
    }
    return reading;
}

// The sampler over logs in a folder of its own: a link bound to the loopback adapter, with a "headset" at 127.0.0.1
// that answers its pings; live spikes, and SteamVR starting a new log.
void TestSamplerWithLogs() {
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() /
        ("vectorxr_link_tests_" + std::to_string(LinkClock::now().time_since_epoch().count()));
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const auto link = folder / "driver_vrlink.txt";
    const auto clients = folder / "remote_connections.txt";
    // History: an old session that ended, then the current one.
    Append(link, std::string(kStart) + "\n" + kBindLan + "\n" + kShutdown + "\n" + kStart + "\n" +
                     "x - SVLDataLinkUber::AddAndInitLinkTransfer 127.0.0.1 (BIND)\n" + kEstimate + "\n" + kSpike +
                     "\n");
    Append(clients,
           "[2026-12-06 21:09:54] Client 1 (frame) added standby direct connection 0x6a1 at 127.0.0.1:27036\n");
    LinkMonitor monitor;
    monitor.SetLogsFolder(folder);
    monitor.SetWanted(true);
    LinkReading reading = WaitFor(monitor, [](const LinkReading& r) { return r.ping.sent >= 2 && r.send_mbps; });
    Expect(reading.active, "the link in the log was not found");
    Expect(reading.headset == 0x7F000001u, "the headset on the bound adapter was not found");
    Expect(reading.estimate_mbps && Near(*reading.estimate_mbps, 232.0, 1e-9), "the estimate was not read");
    Expect(reading.spikes == 0, "a spike from the log's history was counted");
    Expect(reading.ping.sent >= 2 && reading.ping.lost == 0 && reading.ping.last_ms && *reading.ping.last_ms < 50.0,
           "the loopback did not answer its pings");
    Expect(reading.send_mbps.has_value(), "the bound adapter's rate was not read");
    // A spike written now counts.
    Append(link, std::string(kSpike) + "\n");
    reading = WaitFor(monitor, [](const LinkReading& r) { return r.spikes == 1; });
    Expect(reading.spikes == 1, "a live spike was not counted");
    // A line written in two parts is read once whole.
    Append(link, "x - Link BW: Est 1");
    std::this_thread::sleep_for(400ms);
    Append(link, "50.0 Mbit/s (auto: 1)\n");
    reading = WaitFor(monitor, [](const LinkReading& r) { return r.estimate_mbps && *r.estimate_mbps != 232.0; });
    Expect(reading.estimate_mbps && Near(*reading.estimate_mbps, 150.0, 1e-9),
           "a line written in two parts was misread");
    // A spike written while the row was away is history when it comes back.
    monitor.SetWanted(false);
    std::this_thread::sleep_for(600ms);
    Append(link, std::string(kSpike) + "\nx - Link BW: Est 160.0 Mbit/s (auto: 1)\n");
    std::this_thread::sleep_for(600ms);
    monitor.SetWanted(true);
    reading = WaitFor(monitor, [](const LinkReading& r) { return r.estimate_mbps && *r.estimate_mbps == 160.0; });
    Expect(reading.estimate_mbps && Near(*reading.estimate_mbps, 160.0, 1e-9), "the log was not read after a pause");
    Expect(reading.spikes == 1, "a spike written while the row was away was counted live");
    // SteamVR shutting down: no link.
    Append(link, std::string(kShutdown) + "\n");
    reading = WaitFor(monitor, [](const LinkReading& r) { return !r.active; });
    Expect(!reading.active && !reading.headset, "SteamVR's shutdown left the link up");
    // SteamVR starting again renames the log and writes a new one, read whole once noticed. Its lines end in CR LF,
    // as SteamVR writes them: the address at a line's end is read without the CR.
    std::filesystem::rename(link, folder / "driver_vrlink.previous.txt");
    Append(link, std::string(kStart) + "\r\nx - SVLDataLinkUber::AddAndInitLinkTransfer 127.0.0.1\r\n" + kSpike +
                     "\r\n");
    reading = WaitFor(monitor, [](const LinkReading& r) { return r.active; }, kLinkScanPeriod + 3s);
    Expect(reading.active && reading.spikes == 1, "the new log was not followed");
    monitor.Stop();
    std::filesystem::remove_all(folder);
}

// The sampler starts, samples and stops without a headset (or with one, in "live").
void TestMonitor(bool live, std::chrono::seconds run) {
    LinkMonitor monitor;
    if (!live) {
        // No logs: the machine's own Steam Link sessions stay out of the test.
        monitor.SetLogsFolder(std::filesystem::temp_directory_path() / "vectorxr_link_tests_no_logs");
    }
    monitor.SetWanted(true);
    const auto end = LinkClock::now() + run;
    while (LinkClock::now() < end) {
        std::this_thread::sleep_for(live ? 1s : 100ms);
        if (live) {
            const LinkReading reading = monitor.Reading();
            const LinkOsdText text = DescribeLink(reading);
            std::cout << (reading.active ? "link " + std::string(ToString(reading.kind)) + " (" + reading.adapter + ")"
                                         : std::string("no link"))
                      << "  headset " << (reading.headset ? FormatIpv4(*reading.headset) : std::string("?")) << "  |  "
                      << text.ping << " " << text.ping_detail << "  |  " << text.rate << " " << text.rate_detail
                      << "  |  " << text.loss << " " << text.loss_detail << '\n';
        }
    }
    monitor.SetWanted(false);
    monitor.SetWanted(true);
    const auto stop_start = LinkClock::now();
    monitor.Stop();
    Expect(LinkClock::now() - stop_start < 1s, "stopping the sampler took a second or more");
    Expect(!monitor.Reading().active, "a stopped sampler kept its reading");
    // Started again after a stop.
    monitor.SetWanted(true);
    std::this_thread::sleep_for(300ms);
    monitor.Stop();
}

} // namespace

int main(int argc, char** argv) {
    TestIpv4();
    TestLog();
    TestClients();
    TestPings();
    TestRateAndKind();
    TestText();
    TestSamplerWithLogs();
    // live [seconds]: follows this machine's Steam logs and pings the headset, printing a reading each second.
    const bool live = argc > 1 && std::string(argv[1]) == "live";
    TestMonitor(live, std::chrono::seconds(live && argc > 2 ? std::max(2, std::atoi(argv[2])) : live ? 30 : 1));
    std::cout << "Link row: addresses, SteamVR log, Steam Link clients, pings, rate, adapter kind, text and sampler "
                 "lifecycle passed.\n";
    return 0;
}
