#pragma once
#include "ieum/itda/event_loop.hpp"
#include <functional>
#include <sys/types.h>

// A few background threads for calls that block: name lookups and reads from disk.
namespace ieum::itda::detail {

enum class Lane { calls, heavy, compress }; // long work is kept apart from lookups and reads; compression also from password hashing

// Runs work on one of them and waits for it on the loop running this thread; false when the deadline passed first.
// work may outlive the caller, so it must own what it uses, and it must not throw.
Task<bool> run_aside(std::function<void()> work, Deadline deadline = no_deadline, Lane lane = Lane::calls);

// Before sendfile: unless both ends of the range are in the page cache, reads it on a background thread.
Task<> warm_file(int fd, off_t at, std::size_t count);

} // namespace ieum::itda::detail
