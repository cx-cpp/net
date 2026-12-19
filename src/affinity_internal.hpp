#pragma once

namespace ieum::net::detail {

// For a helper thread: gives back the CPUs that pin_thread() took from the thread that started it.
void unpin_helper() noexcept;

} // namespace ieum::net::detail
