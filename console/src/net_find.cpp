// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Network cameras, part 1: the small helpers, what WS-Discovery and mDNS
// answers say, the ONVIF conversation and the VISCA command bytes. No
// threads here; the net hub (net_hub.cpp) runs them.
#include "playplay/cast/discover.hpp"
#include "playplay/console/net.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace playplay::console {

// ------------------------------------------------------------------ SHA-1

namespace {

std::uint32_t rol(std::uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

std::string lower(std::string_view s) {
    std::string o(s);
    for (char& c : o)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

} // namespace

std::string sha1_raw(std::string_view s) {
    std::uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    std::string m(s);
    const std::uint64_t bits = std::uint64_t(s.size()) * 8;
    m.push_back(char(0x80));
    while (m.size() % 64 != 56)
        m.push_back('\0');
    for (int i = 7; i >= 0; --i)
        m.push_back(char((bits >> (i * 8)) & 0xFF));
    for (std::size_t off = 0; off < m.size(); off += 64) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const auto* p = reinterpret_cast<const unsigned char*>(m.data() + off + std::size_t(i) * 4);
            w[i] = std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
        }
        for (int i = 16; i < 80; ++i)
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f, k;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const std::uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol(b, 30);
            b = a;
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    std::string out;
    for (std::uint32_t v : h)
        for (int i = 3; i >= 0; --i)
            out.push_back(char((v >> (i * 8)) & 0xFF));
    return out;
}

std::string base64(std::string_view s) {
    static const char* const t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    std::size_t i = 0;
    for (; i + 2 < s.size(); i += 3) {
        const std::uint32_t v = std::uint32_t(static_cast<unsigned char>(s[i])) << 16 |
                                std::uint32_t(static_cast<unsigned char>(s[i + 1])) << 8 |
                                static_cast<unsigned char>(s[i + 2]);
        out += t[v >> 18];
        out += t[(v >> 12) & 63];
        out += t[(v >> 6) & 63];
        out += t[v & 63];
    }
    if (i + 1 == s.size()) {
        const std::uint32_t v = std::uint32_t(static_cast<unsigned char>(s[i])) << 16;
        out += t[v >> 18];
        out += t[(v >> 12) & 63];
        out += "==";
    } else if (i + 2 == s.size()) {
        const std::uint32_t v = std::uint32_t(static_cast<unsigned char>(s[i])) << 16 |
                                std::uint32_t(static_cast<unsigned char>(s[i + 1])) << 8;
        out += t[v >> 18];
        out += t[(v >> 12) & 63];
        out += t[(v >> 6) & 63];
        out += '=';
    }
    return out;
}

// -------------------------------------------------------------------- XML

namespace {

/// Finds the next start tag whose local name is `local`, from `from`.
/// Returns the position just past '>' (npos if none), and the tag's text.
std::size_t find_start(std::string_view xml, std::string_view local, std::size_t from, std::string& qname,
                       std::string_view& tag, bool& empty) {
    while (from < xml.size()) {
        const std::size_t lt = xml.find('<', from);
        if (lt == std::string_view::npos || lt + 1 >= xml.size())
            return std::string_view::npos;
        const char c0 = xml[lt + 1];
        if (c0 == '/' || c0 == '?' || c0 == '!') {
            from = lt + 2;
            continue;
        }
        std::size_t e = lt + 1;
        while (e < xml.size() && !std::isspace(static_cast<unsigned char>(xml[e])) && xml[e] != '>' && xml[e] != '/')
            ++e;
        const std::string_view name = xml.substr(lt + 1, e - lt - 1);
        const std::size_t colon = name.find(':');
        const std::string_view ln = colon == std::string_view::npos ? name : name.substr(colon + 1);
        const std::size_t gt = xml.find('>', e);
        if (gt == std::string_view::npos)
            return std::string_view::npos;
        if (ln == local) {
            qname = std::string(name);
            tag = xml.substr(lt, gt - lt + 1);
            empty = gt > 0 && xml[gt - 1] == '/';
            return gt + 1;
        }
        from = gt + 1;
    }
    return std::string_view::npos;
}

std::string decode_entities(std::string_view s) {
    std::string o;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') {
            o += s[i];
            continue;
        }
        const std::size_t semi = s.find(';', i);
        if (semi == std::string_view::npos || semi - i > 8) {
            o += s[i];
            continue;
        }
        const std::string_view ent = s.substr(i + 1, semi - i - 1);
        if (ent == "amp")
            o += '&';
        else if (ent == "lt")
            o += '<';
        else if (ent == "gt")
            o += '>';
        else if (ent == "quot")
            o += '"';
        else if (ent == "apos")
            o += '\'';
        else {
            o += s.substr(i, semi - i + 1);
        }
        i = semi;
    }
    return o;
}

std::string trim_ws(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return std::string(s.substr(a, b - a));
}

std::vector<std::string> split_ws(std::string_view s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
            ++i;
        std::size_t j = i;
        while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j])))
            ++j;
        if (j > i)
            out.emplace_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

} // namespace

std::vector<std::string> xml_elements(std::string_view xml, std::string_view local) {
    std::vector<std::string> out;
    std::size_t from = 0;
    while (true) {
        std::string q;
        std::string_view tag;
        bool empty = false;
        const std::size_t start = find_start(xml, local, from, q, tag, empty);
        if (start == std::string_view::npos)
            break;
        if (empty) {
            out.emplace_back();
            from = start;
            continue;
        }
        // The matching close tag, counting nested elements of the same name.
        const std::string open = "<" + q, close = "</" + q;
        int depth = 1;
        std::size_t p = start;
        std::size_t end = std::string_view::npos;
        while (depth > 0) {
            const std::size_t c = xml.find(close, p);
            if (c == std::string_view::npos)
                break;
            std::size_t o = xml.find(open, p);
            while (o != std::string_view::npos && o < c) {
                const char nx = o + open.size() < xml.size() ? xml[o + open.size()] : '>';
                if (nx == '>' || nx == '/' || std::isspace(static_cast<unsigned char>(nx))) {
                    const std::size_t gt = xml.find('>', o);
                    if (gt != std::string_view::npos && xml[gt - 1] != '/')
                        ++depth;
                }
                o = xml.find(open, o + 1);
            }
            if (--depth == 0)
                end = c;
            p = c + close.size();
        }
        if (end == std::string_view::npos)
            break;
        std::string_view inner = xml.substr(start, end - start);
        // Leave elements as they are; decode text only when there are none.
        out.push_back(inner.find('<') == std::string_view::npos ? decode_entities(trim_ws(inner))
                                                                 : std::string(inner));
        from = end + close.size();
    }
    return out;
}

std::string xml_text(std::string_view xml, std::string_view local) {
    auto v = xml_elements(xml, local);
    return v.empty() ? std::string() : v.front();
}

std::string xml_attr(std::string_view xml, std::string_view local, std::string_view attr) {
    std::string q;
    std::string_view tag;
    bool empty = false;
    if (find_start(xml, local, 0, q, tag, empty) == std::string_view::npos)
        return {};
    std::size_t p = 0;
    while (true) {
        p = tag.find(attr, p);
        if (p == std::string_view::npos)
            return {};
        const bool word_start = p > 0 && (std::isspace(static_cast<unsigned char>(tag[p - 1])) || tag[p - 1] == ':');
        std::size_t e = p + attr.size();
        while (e < tag.size() && std::isspace(static_cast<unsigned char>(tag[e])))
            ++e;
        if (word_start && e < tag.size() && tag[e] == '=') {
            ++e;
            while (e < tag.size() && std::isspace(static_cast<unsigned char>(tag[e])))
                ++e;
            if (e < tag.size() && (tag[e] == '"' || tag[e] == '\'')) {
                const char qc = tag[e];
                const std::size_t close = tag.find(qc, e + 1);
                if (close != std::string_view::npos)
                    return decode_entities(tag.substr(e + 1, close - e - 1));
            }
            return {};
        }
        p += attr.size();
    }
}

std::string xml_escape(std::string_view s) {
    std::string o;
    for (char c : s) {
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        case '\'': o += "&apos;"; break;
        default: o += c;
        }
    }
    return o;
}

std::string percent_decode(std::string_view s) {
    std::string o;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            o += char(std::stoi(std::string(s.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

// -------------------------------------------------------------- discovery

const char* to_string(NetKind k) noexcept {
    switch (k) {
    case NetKind::Onvif: return "onvif";
    case NetKind::Ndi: return "ndi";
    case NetKind::Rtsp: return "rtsp";
    }
    return "?";
}

std::string onvif_probe(std::string_view message_id) {
    return std::string(
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
               "<e:Envelope xmlns:e=\"http://www.w3.org/2003/05/soap-envelope\" "
               "xmlns:w=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
               "xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
               "xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\">"
               "<e:Header><w:MessageID>uuid:") +
           std::string(message_id) +
           "</w:MessageID>"
           "<w:To e:mustUnderstand=\"true\">urn:schemas-xmlsoap-org:ws:2005:04:discovery</w:To>"
           "<w:Action e:mustUnderstand=\"true\">http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</w:Action>"
           "</e:Header><e:Body><d:Probe><d:Types>dn:NetworkVideoTransmitter</d:Types></d:Probe></e:Body>"
           "</e:Envelope>";
}

namespace {

std::string host_of(std::string_view url) {
    const std::size_t s = url.find("://");
    if (s == std::string_view::npos)
        return {};
    std::string_view r = url.substr(s + 3);
    r = r.substr(0, r.find_first_of("/?#"));
    if (const std::size_t at = r.rfind('@'); at != std::string_view::npos)
        r = r.substr(at + 1);
    if (!r.empty() && r.front() == '[')
        return std::string(r.substr(1, r.find(']') == std::string_view::npos ? r.size() - 1 : r.find(']') - 1));
    return std::string(r.substr(0, r.find(':')));
}

std::string service_prefix(const std::string& instance, std::string_view service) {
    const std::string li = lower(instance), ls = "." + lower(service);
    if (li.size() > ls.size() && li.compare(li.size() - ls.size(), ls.size(), ls) == 0)
        return instance.substr(0, instance.size() - ls.size());
    return instance;
}

} // namespace

std::vector<NetSource> parse_probe_matches(std::string_view xml) {
    std::vector<NetSource> out;
    for (const std::string& m : xml_elements(xml, "ProbeMatch")) {
        NetSource s;
        s.kind = NetKind::Onvif;
        const auto addrs = split_ws(xml_text(m, "XAddrs"));
        for (const auto& a : addrs) // the first plain http address wins
            if (a.rfind("http://", 0) == 0 && s.service.empty())
                s.service = a;
        if (s.service.empty() && !addrs.empty())
            s.service = addrs.front();
        if (s.service.empty())
            continue;
        s.address = host_of(s.service);
        std::string ep = xml_text(xml_text(m, "EndpointReference"), "Address");
        if (ep.rfind("urn:uuid:", 0) == 0)
            ep = ep.substr(9);
        s.id = "onvif-" + device_id(ep.empty() ? s.service : ep);
        const std::string types = lower(xml_text(m, "Types"));
        if (types.find("ptz") != std::string::npos)
            s.ptz = true;
        for (const auto& sc : split_ws(xml_text(m, "Scopes"))) {
            const std::string l = lower(sc);
            const std::string base = "onvif://www.onvif.org/";
            if (l.rfind(base, 0) != 0)
                continue;
            const std::string rest = sc.substr(base.size());
            if (lower(rest).rfind("name/", 0) == 0 && s.name.empty())
                s.name = percent_decode(rest.substr(5));
            else if (lower(rest).rfind("hardware/", 0) == 0 && s.model.empty())
                s.model = percent_decode(rest.substr(9));
            else if (lower(rest).rfind("type/ptz", 0) == 0)
                s.ptz = true;
        }
        for (char& c : s.name)
            if (c == '_')
                c = ' ';
        if (s.name.empty())
            s.name = s.model.empty() ? "ONVIF camera " + s.address : s.model;
        out.push_back(std::move(s));
    }
    return out;
}

NetSource ndi_source(const cast::MdnsService& m) {
    NetSource s;
    s.kind = NetKind::Ndi;
    s.name = service_prefix(m.instance, "_ndi._tcp.local");
    s.service = s.name;
    s.address = m.address;
    s.id = "ndi-" + device_id(s.name);
    return s;
}

NetSource rtsp_source(const cast::MdnsService& m) {
    NetSource s;
    s.kind = NetKind::Rtsp;
    s.name = service_prefix(m.instance, "_rtsp._tcp.local");
    s.address = m.address;
    std::string path;
    if (auto it = m.txt.find("path"); it != m.txt.end())
        path = it->second;
    while (!path.empty() && path.front() == '/')
        path.erase(path.begin());
    if (!s.address.empty())
        s.url = "rtsp://" + s.address + ":" + std::to_string(m.port ? m.port : 554) + "/" + path;
    s.id = "rtsp-" + device_id(s.name);
    return s;
}

// ------------------------------------------------------------------ ONVIF

std::string onvif_digest(std::string_view nonce, std::string_view created, std::string_view password) {
    std::string all(nonce);
    all.append(created);
    all.append(password);
    return base64(sha1_raw(all));
}

std::string onvif_envelope(std::string_view body, const OnvifAuth* auth, std::string_view nonce,
                           std::string_view created) {
    std::string e = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                    "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\">";
    if (auth && !auth->user.empty()) {
        e += "<s:Header><Security s:mustUnderstand=\"1\" "
             "xmlns=\"http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd\">"
             "<UsernameToken><Username>" +
             xml_escape(auth->user) +
             "</Username><Password Type=\"http://docs.oasis-open.org/wss/2004/01/"
             "oasis-200401-wss-username-token-profile-1.0#PasswordDigest\">" +
             onvif_digest(nonce, created, auth->password) +
             "</Password><Nonce EncodingType=\"http://docs.oasis-open.org/wss/2004/01/"
             "oasis-200401-wss-soap-message-security-1.0#Base64Binary\">" +
             base64(nonce) +
             "</Nonce><Created xmlns=\"http://docs.oasis-open.org/wss/2004/01/"
             "oasis-200401-wss-wssecurity-utility-1.0.xsd\">" +
             std::string(created) + "</Created></UsernameToken></Security></s:Header>";
    }
    e += "<s:Body>";
    e += body;
    e += "</s:Body></s:Envelope>";
    return e;
}

bool parse_capabilities(std::string_view xml, OnvifInfo& out) {
    const std::string media = xml_text(xml, "Media");
    const std::string ptz = xml_text(xml, "PTZ");
    if (!media.empty())
        out.media_url = xml_text(media, "XAddr");
    if (!ptz.empty())
        out.ptz_url = xml_text(ptz, "XAddr");
    return !out.media_url.empty();
}

bool parse_profiles(std::string_view xml, OnvifInfo& out) {
    const auto profiles = xml_elements(xml, "Profiles");
    if (profiles.empty())
        return false;
    out.profile = xml_attr(xml, "Profiles", "token");
    out.ptz = !xml_elements(profiles.front(), "PTZConfiguration").empty();
    return !out.profile.empty();
}

bool parse_stream_uri(std::string_view xml, OnvifInfo& out) {
    out.stream_url = xml_text(xml_text(xml, "MediaUri"), "Uri");
    if (out.stream_url.empty())
        out.stream_url = xml_text(xml, "Uri");
    return !out.stream_url.empty();
}

std::string preset_token(std::string_view xml, int n) {
    if (n < 1)
        return {};
    std::size_t from = 0;
    std::vector<std::pair<std::string, std::string>> all; // token, name
    while (true) {
        std::string q;
        std::string_view tag;
        bool empty = false;
        const std::size_t at = find_start(xml, "Preset", from, q, tag, empty);
        if (at == std::string_view::npos)
            break;
        const std::string token = xml_attr(tag, "Preset", "token");
        std::string name;
        if (!empty) {
            const std::size_t close = xml.find("</" + q, at);
            name = xml_text(xml.substr(at, close == std::string_view::npos ? xml.size() - at : close - at), "Name");
        }
        all.emplace_back(token, name);
        from = at;
    }
    const std::string want = std::to_string(n);
    for (const auto& [t, nm] : all)
        if (nm == want || nm == "PlayPlay " + want)
            return t;
    return std::size_t(n) <= all.size() ? all[std::size_t(n) - 1].first : std::string();
}

std::string soap_fault(std::string_view xml) {
    const auto faults = xml_elements(xml, "Fault");
    if (faults.empty())
        return {};
    std::string why = xml_text(xml_text(faults.front(), "Reason"), "Text");
    if (why.empty())
        why = xml_text(faults.front(), "faultstring");
    return why.empty() ? std::string("the camera refused it") : why;
}

namespace {

std::string random_bytes(std::size_t n) {
    std::string s(n, '\0');
    const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        std::size_t got = 0;
        while (got < n) {
            const ssize_t r = ::read(fd, s.data() + got, n - got);
            if (r <= 0)
                break;
            got += std::size_t(r);
        }
        ::close(fd);
    }
    return s;
}

std::string utc_now() {
    char b[32];
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    ::gmtime_r(&t, &tm);
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return b;
}

} // namespace

/// One SOAP request to an ONVIF service. Used by onvif_query and the PTZ head.
bool soap_call(const std::string& url, const std::string& action, const std::string& body, const OnvifAuth* auth,
               std::string& reply, std::string* error, int timeout_ms) {
    std::string host, path;
    std::uint16_t port = 0;
    if (!cast::split_url(url, host, port, path)) {
        if (error)
            *error = url.rfind("https://", 0) == 0 ? "cameras that only speak https aren't supported yet"
                                                   : "that isn't an http address";
        return false;
    }
    const std::string env = onvif_envelope(body, auth, random_bytes(16), utc_now());
    cast::HttpResult r;
    const std::string headers = "Content-Type: application/soap+xml; charset=utf-8; action=\"" + action + "\"\r\n";
    std::string err;
    if (!cast::http_request(host, port, "POST", path, headers, env, r, timeout_ms, &err)) {
        if (error)
            *error = "the camera didn't answer (" + err + ")";
        return false;
    }
    reply = std::move(r.body);
    if (r.status == 401 || (r.status != 200 && lower(reply).find("notauthorized") != std::string::npos)) {
        if (error)
            *error = "the camera turned down the user name or password (check its clock too)";
        return false;
    }
    if (r.status != 200) {
        if (error) {
            const std::string f = soap_fault(reply);
            *error = f.empty() ? "the camera answered HTTP " + std::to_string(r.status) : f;
        }
        return false;
    }
    return true;
}

bool onvif_query(const std::string& device_url, const OnvifAuth& auth, OnvifInfo& out, std::string* error) {
    std::string x;
    const OnvifAuth* a = auth.user.empty() ? nullptr : &auth;
    if (soap_call(device_url, "http://www.onvif.org/ver10/device/wsdl/GetDeviceInformation",
                  "<GetDeviceInformation xmlns=\"http://www.onvif.org/ver10/device/wsdl\"/>", a, x, nullptr, 3000)) {
        out.manufacturer = xml_text(x, "Manufacturer");
        out.model = xml_text(x, "Model");
    }
    if (!soap_call(device_url, "http://www.onvif.org/ver10/device/wsdl/GetCapabilities",
                   "<GetCapabilities xmlns=\"http://www.onvif.org/ver10/device/wsdl\"><Category>All</Category>"
                   "</GetCapabilities>",
                   a, x, error, 4000))
        return false;
    if (!parse_capabilities(x, out)) {
        if (error)
            *error = "the camera has no media service";
        return false;
    }
    if (!soap_call(out.media_url, "http://www.onvif.org/ver10/media/wsdl/GetProfiles",
                   "<GetProfiles xmlns=\"http://www.onvif.org/ver10/media/wsdl\"/>", a, x, error, 4000))
        return false;
    if (!parse_profiles(x, out)) {
        if (error)
            *error = "the camera has no media profile";
        return false;
    }
    if (!soap_call(out.media_url, "http://www.onvif.org/ver10/media/wsdl/GetStreamUri",
                   "<GetStreamUri xmlns=\"http://www.onvif.org/ver10/media/wsdl\"><StreamSetup>"
                   "<Stream xmlns=\"http://www.onvif.org/ver10/schema\">RTP-Unicast</Stream>"
                   "<Transport xmlns=\"http://www.onvif.org/ver10/schema\"><Protocol>RTSP</Protocol></Transport>"
                   "</StreamSetup><ProfileToken>" +
                       xml_escape(out.profile) + "</ProfileToken></GetStreamUri>",
                   a, x, error, 4000))
        return false;
    if (!parse_stream_uri(x, out)) {
        if (error)
            *error = "the camera gave no stream address";
        return false;
    }
    if (out.ptz_url.empty())
        out.ptz = false;
    return true;
}

// ------------------------------------------------------------------ VISCA

namespace {
std::uint8_t speed(double v, int top) {
    const double a = std::min(1.0, std::fabs(v));
    return std::uint8_t(std::clamp(1 + int(std::lround(a * (top - 1))), 1, top));
}
} // namespace

std::vector<std::uint8_t> visca_pan_tilt(double pan, double tilt) {
    const std::uint8_t p = pan < 0 ? 0x01 : pan > 0 ? 0x02 : 0x03;
    const std::uint8_t t = tilt > 0 ? 0x01 : tilt < 0 ? 0x02 : 0x03;
    return {0x81, 0x01, 0x06, 0x01, speed(pan, 0x18), speed(tilt, 0x14), p, t, 0xFF};
}

std::vector<std::uint8_t> visca_zoom(double zoom) {
    const std::uint8_t s = std::uint8_t(std::clamp(int(std::lround(std::min(1.0, std::fabs(zoom)) * 7)), 0, 7));
    const std::uint8_t b = zoom > 0 ? std::uint8_t(0x20 | s) : zoom < 0 ? std::uint8_t(0x30 | s) : 0x00;
    return {0x81, 0x01, 0x04, 0x07, b, 0xFF};
}

std::vector<std::uint8_t> visca_preset(int n, bool save) {
    const std::uint8_t mem = std::uint8_t(std::clamp(n - 1, 0, 127));
    return {0x81, 0x01, 0x04, 0x3F, std::uint8_t(save ? 0x01 : 0x02), mem, 0xFF};
}

std::vector<std::uint8_t> visca_home() { return {0x81, 0x01, 0x06, 0x04, 0xFF}; }

std::vector<std::uint8_t> visca_over_ip(const std::vector<std::uint8_t>& cmd, std::uint32_t seq) {
    std::vector<std::uint8_t> out = {0x01, 0x00, std::uint8_t(cmd.size() >> 8), std::uint8_t(cmd.size() & 0xFF),
                                     std::uint8_t(seq >> 24), std::uint8_t(seq >> 16), std::uint8_t(seq >> 8),
                                     std::uint8_t(seq)};
    out.insert(out.end(), cmd.begin(), cmd.end());
    return out;
}

const std::vector<std::string>& ptz_kinds() {
    static const std::vector<std::string> k = {"none", "onvif", "visca-ip", "visca-udp", "visca-tcp"};
    return k;
}

} // namespace playplay::console
