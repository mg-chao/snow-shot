// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotpinnedwindow.h"

#include "snow_shot/presentation/components/windowconfirmation.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
#include "snow_shot/presentation/pinnedwindowselectioncontroller.h"
#include "snow_shot/presentation/pinnedwindowstackingcoordinator.h"
#include "snow_shot/storage/settingsadapters.h"
#include "widgets/message.h"
#include "widgets/modal.h"

#include <QScopeGuard>
#include <QSet>

#include <algorithm>
#include <utility>

QList<QPointer<ScreenshotPinnedWindow>>& ScreenshotPinnedWindow::livePinnedWindows() {
    static QList<QPointer<ScreenshotPinnedWindow>> windows;
    return windows;
}

ScreenshotPinnedWindow::CloseTargets ScreenshotPinnedWindow::groupCloseTargets(
    const QList<QPointer<ScreenshotPinnedWindow>>& keep) const {
    CloseTargets targets;
    targets.groupId = m_groupManager ? m_groupManager->activeGroupId() : groupId();
    QSet<QString> liveIds;
    QSet<ScreenshotPinnedWindow*> kept;
    for (const auto& window : keep)
        kept.insert(window);
    for (const auto& window : livePinnedWindows()) {
        if (!window || !window->m_presented || window->isClosing() ||
            window->m_groupManager != m_groupManager)
            continue;
        liveIds.insert(window->persistenceId());
        if (window->groupId() == targets.groupId && !kept.contains(window))
            targets.windows.append(window);
    }
    if (m_unpresentedGroupPins)
        targets.unpresented = m_unpresentedGroupPins(targets.groupId, liveIds);
    return targets;
}

bool ScreenshotPinnedWindow::removeWindowRecords(
    QWidget* owner, const std::shared_ptr<ClosePersistence>& store, const QVector<QString>& ids,
    snow_shot::storage::PinnedWindowCloseIntent intent) {
    if (ids.isEmpty() || !store)
        return true;
    const bool destroy = intent == snow_shot::storage::PinnedWindowCloseIntent::Destroy;
    if (!store->remove && destroy)
        return true;
    const QPointer<QWidget> feedbackOwner(owner);
    if (store->remove && store->remove(ids))
        return true;
    adqt::widgets::AdMessage::Request request;
    request.key = QStringLiteral("pinned-selection-operation");
    request.content = destroy ? tr("The pinned windows could not be destroyed")
                              : tr("Could not close %n pinned window(s)", nullptr, int(ids.size()));
    adqt::widgets::AdMessageService::error(std::move(request), feedbackOwner);
    return false;
}

bool ScreenshotPinnedWindow::requestDestroy() {
    if (isClosing())
        return false;
    const QPointer<ScreenshotPinnedWindow> guard(this);
    if (!isLiveWindow() && !m_persistenceId.isEmpty() &&
        !removeWindowRecords(this, m_closePersistence, {m_persistenceId},
                             snow_shot::storage::PinnedWindowCloseIntent::Destroy))
        return false;
    if (guard)
        retireRemovedWindow();
    return true;
}

void ScreenshotPinnedWindow::retireRemovedWindow() {
    queueRemovedWindowClose(snow_shot::storage::PinnedWindowCloseIntent::Destroy);
}

void ScreenshotPinnedWindow::queueRemovedWindowClose(
    snow_shot::storage::PinnedWindowCloseIntent intent) {
    if (isClosing())
        return;
    if (isLiveWindow()) {
        closeLiveWindow();
        return;
    }
    // Removal has already succeeded. No renderer, source or OCR data is needed.
    m_persistenceEnabled = false;
    stopAttentionShake();
    snow_shot::storage::PinnedWindowRecord identity;
    identity.id = m_persistenceId;
    identity.groupId = m_groupId;
    queueClose({intent, std::move(identity)});
}

void ScreenshotPinnedWindow::confirmDestroy() {
    requestCloseCommand(CloseCommand::Destroy);
}

struct ScreenshotPinnedWindow::CloseBatch {
    using Intent = snow_shot::storage::PinnedWindowCloseIntent;
    using Store = std::shared_ptr<ClosePersistence>;

    struct Target {
        QPointer<ScreenshotPinnedWindow> window;
        QString id;
        quint64 generation;
        bool exitAnnotation;

        bool operator==(const Target&) const = default;
        bool current() const {
            return window && !window->isClosing() && window->persistenceId() == id &&
                   window->m_presentationGeneration == generation;
        }
        Store store() const {
            return window->isLiveWindow() ? nullptr : window->m_closePersistence;
        }
    };
    CloseCommand command;
    QList<Target> targets;
    QString groupId;
    snow_shot::storage::UnpresentedPins unpresented;
    int count = 0;
    std::optional<quint64> selectionRevision;
    quint64 ownerGeneration;
    QPointer<adqt::widgets::AdModal> modal;
    QMetaObject::Connection selectionChanged;

    bool destroy() const {
        return command == CloseCommand::Destroy || command == CloseCommand::DestroyDisplayed;
    }
    bool shared() const {
        return selectionRevision || command == CloseCommand::DestroyDisplayed ||
               command == CloseCommand::CloseDisplayed || command == CloseCommand::CloseAll;
    }
    void apply(ScreenshotPinnedWindow& owner);

  private:
    enum class Action { Save, Remove, Rejected };
    struct StoreBatch {
        Action action = Action::Save;
        QPointer<ScreenshotPinnedWindow> feedbackOwner;
        QVector<QString> removals;
        QVector<snow_shot::storage::PinnedWindowRecord> snapshots;
    };
    using StoreBatches = QHash<Store, StoreBatch>;

    bool resolveTargets(const ScreenshotPinnedWindow& owner);
    StoreBatches prepareStores(Intent intent) const;
    void closeWindows() const;
    static void unregisterWindows(const QList<QPointer<ScreenshotPinnedWindow>>& windows);
};

bool ScreenshotPinnedWindow::reuseOrDismissCloseConfirmation(const CloseBatch& next, bool confirm) {
    const auto pending = m_pendingCloseBatch;
    if (!pending || !pending->modal || !pending->modal->isOpen())
        return false;
    if (confirm && !isClosing() && m_presentationGeneration == pending->ownerGeneration &&
        pending->command == next.command && pending->selectionRevision == next.selectionRevision &&
        pending->targets == next.targets && pending->groupId == next.groupId &&
        pending->unpresented == next.unpresented) {
        pending->modal->present();
        return true;
    }
    pending->modal->reject();
    return false;
}

void ScreenshotPinnedWindow::requestCloseCommand(CloseCommand command, bool useSelection) {
    if (isClosing())
        return;
    if (command == CloseCommand::CloseAll) {
        runCloseBatch(command, groupCloseTargets({}));
        return;
    }
    const auto members =
        useSelection ? commandWindows() : QList<QPointer<ScreenshotPinnedWindow>>{this};
    const bool selected = members.size() > 1;
    if (command == CloseCommand::CloseOthers)
        runCloseBatch(command, groupCloseTargets(members), selected);
    else
        runCloseBatch(command, {members}, selected);
}

void ScreenshotPinnedWindow::runCloseBatch(CloseCommand command, const CloseTargets& targets,
                                           bool selectionDependent) {
    using adqt::widgets::AdModal;
    if (isClosing() || targets.isEmpty())
        return;
    const snow_shot::storage::PinToScreenSettings settings;
    auto batch = std::make_shared<CloseBatch>();
    batch->command = command;
    batch->groupId = targets.groupId;
    batch->unpresented = targets.unpresented;
    batch->count = static_cast<int>(batch->unpresented.size());
    batch->ownerGeneration = m_presentationGeneration;
    if (selectionDependent)
        batch->selectionRevision = m_selectionController->selectionRevision();
    const bool exitFirst = !batch->destroy() && settings.exitAnnotationModeBeforeClosing();
    QSet<ScreenshotPinnedWindow*> seen;
    for (const auto& window : targets.windows) {
        if (!window || window->isClosing() || seen.contains(window))
            continue;
        seen.insert(window);
        const bool exitAnnotation = exitFirst && window->editModeRequested();
        batch->targets.append(
            {window, window->persistenceId(), window->m_presentationGeneration, exitAnnotation});
        if (!exitAnnotation)
            ++batch->count;
    }
    if (batch->targets.isEmpty() && batch->unpresented.isEmpty())
        return;
    const bool confirm =
        batch->count > 0 && (batch->destroy() ? settings.confirmBeforeDestroyingWindow()
                                              : settings.confirmBeforeClosingWindow());
    const QPointer<ScreenshotPinnedWindow> guard(this);
    if (batch->shared() && m_selectionController) {
        auto* owner = m_selectionController->batchConfirmationOwner();
        if (owner && owner != this && owner->reuseOrDismissCloseConfirmation(*batch, confirm))
            return;
    }
    if (!guard || reuseOrDismissCloseConfirmation(*batch, confirm))
        return;
    if (!guard || isClosing() ||
        (batch->selectionRevision &&
         (!m_selectionController ||
          *batch->selectionRevision != m_selectionController->selectionRevision())))
        return;
    if (!confirm) {
        batch->apply(*this);
        return;
    }

    auto* modal = snow_shot::presentation::modal_window::createConfirmation(
        this, this, {}, [destroy = batch->destroy()] {
            const snow_shot::storage::PinToScreenSettings settings;
            return destroy ? settings.setConfirmBeforeDestroyingWindow(false)
                           : settings.setConfirmBeforeClosingWindow(false);
        });
    batch->modal = modal;
    m_pendingCloseBatch = batch;
    if (batch->shared() && m_selectionController)
        m_selectionController->trackBatchConfirmation(modal);
    if (batch->destroy() && batch->shared()) {
        modal->setObjectName(QStringLiteral("screenshotPinnedSelectionDestroyConfirmation"));
    } else {
        modal->setObjectName(batch->destroy()
                                 ? QStringLiteral("screenshotPinnedDestroyConfirmation")
                                 : QStringLiteral("screenshotPinnedCloseConfirmation"));
    }
    modal->setProperty("pinnedSelectionCount", batch->count);
    modal->setProperty("pinnedDisplayedBatch", command == CloseCommand::DestroyDisplayed ||
                                                   command == CloseCommand::CloseDisplayed);
    if (batch->destroy())
        modal->setAcceptAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
    retranslateCloseConfirmations();
    if (selectionDependent) {
        batch->selectionChanged =
            connect(m_selectionController,
                    &snow_shot::presentation::PinnedWindowSelectionController::selectionChanged,
                    modal, &AdModal::reject);
    }
    if (m_selectionController)
        connect(m_selectionController, &QObject::destroyed, modal, &AdModal::reject);
    connect(modal, &AdModal::accepted, this, [this, batch] {
        if (m_pendingCloseBatch != batch)
            return;
        disconnect(batch->selectionChanged);
        m_pendingCloseBatch.reset();
        batch->apply(*this);
    });
    connect(modal, &AdModal::finished, this, [this, batch] {
        if (m_pendingCloseBatch == batch)
            m_pendingCloseBatch.reset();
    });
    modal->open();
}

bool ScreenshotPinnedWindow::CloseBatch::resolveTargets(const ScreenshotPinnedWindow& owner) {
    if (owner.isClosing() || owner.m_presentationGeneration != ownerGeneration ||
        (selectionRevision &&
         (!owner.m_selectionController ||
          *selectionRevision != owner.m_selectionController->selectionRevision())))
        return false;

    // A restore may have published its window while the confirmation was open.
    if (!unpresented.isEmpty()) {
        for (const auto& window : livePinnedWindows()) {
            if (!window || !window->m_presented || window->isClosing() ||
                window->m_groupManager != owner.m_groupManager)
                continue;
            auto it = unpresented.find(window->persistenceId());
            if (it == unpresented.end())
                continue;
            if (window->groupId() != groupId ||
                it.value() == snow_shot::storage::UnpresentedPinState::Hidden)
                return false;
            targets.append({window, it.key(), window->m_presentationGeneration, false});
            unpresented.erase(it);
        }
    }
    const bool exitFirst =
        !destroy() && snow_shot::storage::PinToScreenSettings().exitAnnotationModeBeforeClosing();
    return std::all_of(targets.cbegin(), targets.cend(), [exitFirst](const auto& target) {
        return target.current() &&
               target.exitAnnotation == (exitFirst && target.window->editModeRequested());
    });
}

void ScreenshotPinnedWindow::CloseBatch::apply(ScreenshotPinnedWindow& owner) {
    if (!resolveTargets(owner))
        return;
    const auto stacking = owner.m_stackingCoordinator;
    if (stacking)
        stacking->beginMutation();
    const auto mutation = qScopeGuard([stacking] {
        if (stacking)
            stacking->endMutation();
    });
    if (!unpresented.isEmpty() &&
        (!owner.m_closeUnpresentedPins || !owner.m_closeUnpresentedPins(groupId, unpresented)))
        return;
    closeWindows();
}

void ScreenshotPinnedWindow::CloseBatch::unregisterWindows(
    const QList<QPointer<ScreenshotPinnedWindow>>& windows) {
    if (windows.size() < 2)
        return; // A single window unregisters itself while finalizing.
    // Displayed pins can have different owners. Each selection must see its
    // accepted members leave together, even when another store rejected removal.
    using Controller = snow_shot::presentation::PinnedWindowSelectionController;
    struct Selection {
        QPointer<Controller> controller;
        QList<QPointer<ScreenshotPinnedWindow>> members;
    };
    QHash<Controller*, Selection> selections;
    for (const auto& window : windows) {
        if (!window || !window->m_selectionController)
            continue;
        auto& selection = selections[window->m_selectionController];
        selection.controller = window->m_selectionController;
        selection.members.append(window);
    }
    for (const auto& selection : std::as_const(selections))
        if (selection.controller)
            selection.controller->unregisterWindows(selection.members);
}

ScreenshotPinnedWindow::CloseBatch::StoreBatches
ScreenshotPinnedWindow::CloseBatch::prepareStores(Intent intent) const {
    // Resolve the policy after confirmation and before capturing any document.
    // A displayed batch can contain windows from several independent stores.
    StoreBatches batches;
    for (const auto& target : targets) {
        if (!target.current() || target.exitAnnotation)
            continue;
        const auto store = target.store();
        auto [batch, inserted] = batches.tryEmplace(store);
        if (inserted && (intent == Intent::Destroy ||
                         (store && store->retainClosedWindows && !store->retainClosedWindows()))) {
            batch->action = Action::Remove;
            // The initiating window may close successfully in a different store.
            batch->feedbackOwner = target.window;
        }
        if (batch->action == Action::Remove && store && !target.id.isEmpty())
            batch->removals.append(target.id);
    }

    for (auto it = batches.begin(); it != batches.end(); ++it) {
        if (it->action == Action::Remove &&
            !removeWindowRecords(it->feedbackOwner, it.key(), it->removals, intent))
            it->action = Action::Rejected;
    }
    return batches;
}

void ScreenshotPinnedWindow::CloseBatch::closeWindows() const {
    struct Prepared {
        Target target;
        FinalizedClose state;
    };
    const auto intent = destroy() ? Intent::Destroy : Intent::Close;
    auto batches = prepareStores(intent);
    QVector<Prepared> prepared;
    QVector<Target> removed;
    QList<QPointer<ScreenshotPinnedWindow>> closing;
    for (const auto& target : targets) {
        if (!target.current())
            continue;
        if (target.exitAnnotation) {
            target.window->setEditMode(false);
            continue;
        }
        const auto action = batches[target.store()].action;
        if (action == Action::Rejected)
            continue;
        if (action == Action::Remove) {
            closing.append(target.window);
            removed.append(target);
            continue;
        }
        auto state = target.window->prepareClose(Intent::Close);
        if (state && target.current()) {
            closing.append(target.window);
            prepared.append({target, std::move(*state)});
        }
    }

    unregisterWindows(closing);
    for (const auto& target : std::as_const(removed))
        if (target.current())
            target.window->queueRemovedWindowClose(intent);

    // Keep the records independent of Qt object lifetimes. A listener may
    // release a window synchronously and the batch still owns its final write.
    for (auto& item : prepared) {
        if (!item.target.current())
            continue;
        const auto store = item.target.store();
        item.target.window->queueClose(item.state);
        if (store && store->close)
            batches[store].snapshots.append(std::move(item.state.snapshot));
    }
    for (auto it = batches.cbegin(); it != batches.cend(); ++it)
        if (!it->snapshots.isEmpty())
            it.key()->close(it->snapshots);
}

void ScreenshotPinnedWindow::retranslateCloseConfirmations() {
    if (!m_pendingCloseBatch || !m_pendingCloseBatch->modal)
        return;
    const auto& batch = *m_pendingCloseBatch;
    auto* modal = batch.modal.data();
    const bool singleWindow =
        (batch.command == CloseCommand::Close || batch.command == CloseCommand::Destroy) &&
        !batch.selectionRevision;
    if (batch.destroy()) {
        if (batch.command == CloseCommand::DestroyDisplayed)
            modal->setWindowTitle(tr("Destroy displayed windows"));
        else if (batch.selectionRevision)
            modal->setWindowTitle(tr("Destroy selected windows"));
        else
            modal->setWindowTitle(tr("Destroy pinned window"));
        modal->setText(singleWindow
                           ? tr("Destroy this pinned window? This action cannot be undone")
                           : tr("Destroy %n pinned window(s)? This action cannot be undone",
                                nullptr, batch.count));
        modal->setAcceptText(tr("Destroy"));
    } else {
        if (batch.command == CloseCommand::CloseOthers)
            modal->setWindowTitle(tr("Close other windows"));
        else
            modal->setWindowTitle(batch.count == 1 ? tr("Close pinned window")
                                                   : tr("Close pinned windows"));
        modal->setText(singleWindow ? tr("Close this pinned window?")
                                    : tr("Close %n pinned window(s)?", nullptr, batch.count));
        modal->setAcceptText(tr("Close"));
    }
    modal->setRejectText(tr("Cancel"));
}
