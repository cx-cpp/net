#pragma once

namespace cx::net::detail {

// For a helper thread: gives back the CPUs that pin_thread() took from the thread that started it.
void unpin_helper() noexcept;

} // namespace cx::net::detail
