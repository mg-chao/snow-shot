// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotocrtranslationspace.h"

namespace snow_shot::presentation {

// Owned by one live overlay. Requests and publication run on the GUI thread.
// Dropping the coordinator cancels both the active worker and the queued snapshot.
class TranslationLayoutCoordinator final
    : public std::enable_shared_from_this<TranslationLayoutCoordinator> {
  public:
    struct Request {
        TranslationLayoutInput input;
        QFont font;
        QColor defaultInk;
    };
    using Publish = std::function<void(std::shared_ptr<const TranslationSpace>, QVector<QRectF>)>;

    TranslationLayoutCoordinator(std::shared_ptr<const TranslationSpace> space, Publish publish);
    void submit(Request request);
    [[nodiscard]] bool busy() const {
        return m_running;
    }

  private:
    struct Worker;
    std::shared_ptr<Worker> m_worker;
    std::optional<Request> m_next;
    Publish m_publish;
    bool m_running = false;
};

} // namespace snow_shot::presentation
