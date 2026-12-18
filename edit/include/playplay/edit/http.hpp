// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// A small HTTP/1.1 client for the model harness: one request per
// connection. https checks the server's certificate and name against the
// system's trusted roots (OpenSSL); there is no way to turn that off.
#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace playplay::edit::http {

struct Url {
    bool tls = false;
    std::string host;
    int port = 80;
    std::string path = "/";
};
std::optional<Url> parse_url(const std::string& url);

using Headers = std::vector<std::pair<std::string, std::string>>;

struct Request {
    std::string method = "POST";
    std::string url;
    Headers headers;
    std::string body;
    int timeout_ms = 120000;
};

struct Response {
    int status = 0;    ///< 0 when no answer came (see error)
    std::string body;
    std::string error; ///< what went wrong before an answer
    Headers headers;
};

Response send(const Request& r);
bool tls_available() noexcept;

} // namespace playplay::edit::http
