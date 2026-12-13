#pragma once
#include "ieum/itda/task.hpp"
#include <string>

// Storing passwords, with scrypt (RFC 7914) from OpenSSL. Part of the TLS module: link ieum::itda_tls.
namespace ieum::itda {

// Both take a tenth of a second or two by design and run on threads of their own, so the loop goes on. Await them in a
// handler. At most 4 run at once, each with 16 MiB; with 64 waiting already they throw http::Error(503). Put http::rate_limit in front of a login.

// The line to store: "$scrypt$ln=14,r=8,p=5$<salt>$<hash>", a new salt each time. Throws http::Error(400) over 1024 bytes.
Task<std::string> hash_password(std::string password);
// Whether password gives the stored line. Pass an empty line for a user that does not exist: false, after as long as a check takes.
Task<bool> verify_password(std::string password, std::string stored);

} // namespace ieum::itda
