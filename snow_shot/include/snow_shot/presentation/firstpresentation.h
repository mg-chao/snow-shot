// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <functional>
#include <utility>

namespace snow_shot::presentation {

// A request owns completion until presentation, rejection or cancellation. Transfer
// ownership before calling code that may finish synchronously or enter a nested loop.
class FirstPresentation final {
  public:
    FirstPresentation() = default;
    explicit FirstPresentation(std::function<void()> completion)
        : m_completion(std::move(completion)) {}
    FirstPresentation(FirstPresentation&& other) noexcept : m_completion(other.take()) {}
    FirstPresentation(const FirstPresentation&) = delete;
    FirstPresentation& operator=(const FirstPresentation&) = delete;
    ~FirstPresentation() {
        if (m_completion)
            m_completion();
    }
    [[nodiscard]] std::function<void()> take() {
        return std::exchange(m_completion, {});
    }

  private:
    std::function<void()> m_completion;
};

} // namespace snow_shot::presentation
