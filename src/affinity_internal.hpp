#pragma once

namespace ieum::itda::detail {

// For a helper thread: gives back the CPUs that pin_thread() took from the thread that started it.
void unpin_helper() noexcept;

} // namespace ieum::itda::detail
