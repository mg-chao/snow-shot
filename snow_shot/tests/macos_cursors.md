# macOS cursor coordination

Screenshot, full-screen canvas, recognition, recording and pinned-image windows
share one cursor coordinator. Qt selects the cursor, including child widgets,
custom bitmap DPI and application overrides. The coordinator keeps Qt's hover
receiver aligned with the window under the pointer without changing keyboard
focus. Pooled controls follow their current transient owner.

## Transparent toolbar regions

Cocoa tracks the full rectangular view even when the toolbar mask excludes
the gap between rows, rounded corners and unused space. Tracking callbacks can
arrive after the underlying canvas has already received a move. Qt can then
deliver a leave to its last non-native child and cache the parent's arrow.
Subsequent moves can reach the canvas without restoring Qt's cursor owner.

The coordinator filters hover events at the top-level QWindow before Qt
dispatches them to children. The toolbar's existing mask defines the holes.
When the toolbar gets the first move, Qt discards the second move at the
same global position. The coordinator hit-tests the original event position
in AppKit and routes the move to the closest native Qt window at that point.
Only managed windows that accept input can receive the move.

A move sent directly to a QWindow can change a widget's hover state while
Qt still considers the toolbar its mouse window. When crossing surfaces,
the coordinator first sends a synchronous window-system enter to the
destination. This lets a modal opened during the move send its leave to
the canvas. Enter and leave handlers can change the layout or open a modal,
so the coordinator rechecks the destination before delivering the move.

The queued hover refresh still checks the live pointer position so a gap over
the desktop ends toolbar hover without sending input to another application.

## Overlapping windows

Both native and corrective enters can precede the previous window's exit.
For any two managed windows, finish the previous hover before Qt replaces
its last widget receiver. Check the native hit before accepting a late
tracking callback. Only spontaneous leaves are candidates for suppression.
Qt's deliberate leave before blocking a window for a modal dialog must reach
the canvas. Button gestures and grabs retain their own routing.

## Refresh and hover repair

Both kinds of refresh recheck the current owner before applying the cursor.
Ordinary moves within an entered window, cursor changes, overrides and native
cursor resets use `invalidateCursor()`. Changes to geometry, eligibility,
grabs or window hover use `invalidateHover()` to also check the child under
the pointer. A queued refresh coalesces both requests and preserves the
hover check. The dispatcher checks grabs and overrides before blocking so
releasing a grab works even with a stationary pointer. The pin adapter calls
`notifyWindowInputChanged()` after changing native click-through because Qt
can discard mouse moves at unchanged coordinates.

A hit can belong to a child or to the window background itself. AppKit
identifies the top-level window. Qt expects native children to receive
their own leaves, so the coordinator uses the nearest native ancestor of
the hovered widget, including the widget itself. The same rule applies
when restoring hover after a modal. Moving between widgets inside a window must
balance their hover events without sending a mouse move to the drawing engine.
After a repair the next queued refresh checks ownership again. An enter
handler can change the layout, so one more repair is allowed for a different
receiver. Rejection, oscillation or repeated replacement cannot start a loop.

## Native compatibility boundary

The repository pins Qt to 6.12.0. `windowcursorhover.cpp` isolates the
coordinator's private Qt dependencies. For a non-native child it calls
`QApplicationPrivate::sendSyntheticEnterLeave` to transfer hover using Qt's
own widget visibility logic. For a missing window enter it calls
`QWindowSystemInterface::handleEnterEvent` with native coordinates.

Qt's visibility helper ignores top-levels. When a control moves away and
exposes the bare window, a synchronous enter on the QWindow updates Qt's
last widget receiver. A scoped filter consumes the duplicate enter and
hover-enter on the already-hovered parent. Then
`QApplicationPrivate::dispatchEnterLeave` ends the descendant hover and
restores the cursor. This completes before a modal can merge a pending
enter into its pre-block leave.

Qt changes its mouse window before native tracking events reach application
filters. When a rejected event would displace a hovered child, the coordinator
checks the native hit and immediately restores the window through the same
enter API. A modal dialog can open before the next queued refresh and needs
the correct window to send its leave. The coordinator filters the repeated
enter before it reaches the child. It never reads or writes Qt's private
mouse-window field.

The Cocoa adapter looks up a window by its native number. It relies on the
top-level Qt view being both the window's content view and the widget's WId.
`QCocoaWindow::setWindowCursor` caches the converted cursor on its native view,
but gates immediate application on key-window or titled-utility status. The
adapter calls the public `NSResponder::cursorUpdate:` callback to apply that
cache after Qt has handled the event, preserving the responder chain and
window activation. Recheck these assumptions and run both cursor tests when
upgrading Qt or macOS.

AppKit can also reset the cursor internally during a later display cycle without
delivering an `NSEvent`. A native run-loop observer compares the current cursor
at the idle boundary after AppKit's work. Only a change invalidates the
coordinator. Its own updates advance the snapshot immediately. This uses no
timer, performs no idle window hit-testing, and routes reconciliation through
the same activation, popup, modal, transparency and drag-ownership checks.
The observer and retained snapshot are released with the coordinator.

## Build integration

Consumers call `snow_shot_link_macos_window_platform(target)` next to their target
declaration. The static `snow_shot_macos_window_platform` target compiles the
native adapters once and owns their cursor dependency. Do not compile the
adapter sources separately or infer linkage by scanning target source filenames.

## Focused validation

Run these commands with the repository's macOS build tools on PATH.

```sh
cmake --build build/snow-shot-macos-arm64-debug --target \
  snow-shot-macos-cursor-tests snow-shot-macos-cursor-native-tests
ctest --test-dir build/snow-shot-macos-arm64-debug --output-on-failure \
  -R '^snow-shot-macos-cursor(-native)?-tests$'
```

The offscreen test covers gaps over both a canvas and the desktop, delayed
tracking events between unmasked windows, missing or rejected enters, layout
changes during enter, sibling and nested controls, and returning to a bare
window. It also checks modal blocking during repairs, coalescing, pooling,
transient ownership, stationary click-through changes, explicit and implicit
grabs, activation, surface recreation, destruction and cursor overrides.

The native test requires an unlocked desktop and existing event-posting
permission. It exercises real non-key windows, focus preservation, native and
non-native child cursors, custom bitmap samples and logical size, stationary
display-cycle reconciliation, nested override restoration, click-through,
occlusion, drags and every connected display. It moves between two toolbar
rows, through the gap and back onto a canvas. With the pointer stationary it
changes the cursor, moves a control over the canvas and opens and closes a
modal dialog. It restores the pointer and previous application
afterward. The pin adapter enforces its own level, so the overlapping test
window sits just below the pin. Bitmap checks compare source samples to avoid
display-dependent color conversions.

Use `-platform cocoa --masked-toolbar-only` to isolate the toolbar checks.
Both fixtures cover consecutive moves over a native canvas, returning to
the toolbar and opening and closing a modal through a gap. The offscreen
fixture also checks delayed tracking callbacks and a canvas that hides
itself during enter.

For a manual negative control, run the native executable with
`-platform cocoa --without-coordinator`. It must fail at the initial non-key
cursor-change assertion. A permission skip, focus failure or hover setup failure
is not a successful negative control.
