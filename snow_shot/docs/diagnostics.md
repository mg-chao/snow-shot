# Keeping diagnostics bounded

## Retrying operations

Report the first failure and changes in cause. Keep that state on the object
that survives retries. Clear it on success. Every request still receives its
own result.

* The pin repository remembers the last index write error until a save commits.
* Live pins share the last reportable capture failure on the window monitor.
  Recreating a stream or receiving a silent timeout leaves it in place. A
  delivered frame clears it. Keep native details in diagnostics and use
  localized text for presentation.
* OCR classifies failures at the point of acquisition. Cache access and
  transfer failures retry after 5, 15 and then 60 seconds in resident mode.
  An invalid installation, incompatible model, missing cache root or invalid
  proxy suspends idle retries. A new request or a relevant configuration change
  allows another attempt. Local cache probes stay silent. Log the cause code
  and selected model even when the platform supplies no diagnostic detail.
  A change of cause counts even if the detail stays the same.

## Free-form messages

`diagnosticspolicy.h` lists the streams eligible for suppression. Each Qt
severity, FFmpeg errors, FFmpeg console output, OCR stderr and updater stderr
has its own allowance. Oversized child lines count against the same allowance
as ordinary lines. Keep lifecycle, operation and crash events outside this
policy so callers can count individual requests and results.

There are two independent limits.

* The session remembers the 64 most recently seen sanitized identities.
  Identity includes severity, category, event, message, source location and
  filtered fields. Child uptime is excluded. Keep the first two observations
  per minute or local date, whichever ends first. Queue eviction or write
  failure returns a slot only within the original interval. A maximum of four
  attempts per identity and interval bounds retries when delivery keeps failing.
* Each stream gets 128 attempts per one-minute monotonic interval. Changing
  values, cache churn, failed delivery and wall-clock changes cannot replenish
  it. A saturated stream is rejected before building the JSON payload.

The Qt and FFmpeg adapters use the same admission decision for console
forwarding. Qt debug messages and native FFmpeg messages below error severity
are console-only. The native fatal and emergency paths remain independent.

The next admitted occurrence of a remembered identity carries
`suppressed_repeats`. If that record is lost, return its count to the same
identity even if the interval has changed. The clean shutdown marker includes
nonzero totals in `suppressed_repeats_total` and `suppressed_by_rate_limit_total`.
Evicting an identity loses its individual count but preserves the totals.
These counts exclude queue and storage losses. Suppression creates no timer
or reporting task.

## Writer ownership and ordering

`diagnosticrecord.cpp` filters fields and sanitizes text before admission.
The session serializes the final sequence number and queue insertion.
`diagnosticqueue.cpp` bounds record count and bytes. Under pressure, higher
severity records can displace informational records. Commands such as flush
and export stay ordered and cannot be displaced.

The writer can record a callback failure once. Processing a writer-generated
record cannot produce another callback record or announce its own file
evictions. Independent discoveries such as a new crash report still pass
through. Once the backlog drains, the writer emits `logger.records_dropped`
directly. It acknowledges the captured count only after a successful write
and flush. Concurrent drops remain pending. Failed reports wait for a
successful append or maintenance pass. The last record is
`session.clean_shutdown`, with `unreported_drops` if necessary.

Queued timestamps determine ordinary segment rotation. The session observes
wall-clock date changes independently, even if another process holds the
maintenance lock. Compare wall time with monotonic time across the full
iteration to detect clock adjustments. Only the condition-variable wait
measures a possible suspension. A slow scan alone cannot request another scan.

If the writer cannot prepare a directory or open a segment, clear the current
file and report logging as unavailable. Flushes fail until a new segment opens.
Recovery clears the temporary error while preserving unrelated errors.

## Storage and exports

`diagnosticstorage.cpp` inventories managed files, including hidden files,
and returns retention results to the writer. Scanning and pruning do not log
their own results. Preserve the path, name, link and active-file checks.

Before evicting history for a record or export, check that reclaimable files
can make enough room under the total limit. A record must also fit its own
date's daily limit after reclaiming eligible text files from that date.
An impossible request leaves room for smaller records. Normal age and storage
limits still apply.

While the maintenance lock is busy, measure usage for a reservation without
deleting files, probing file locks or starting a collector. Each process
accounts for its own subsequent appends. The inventory is a snapshot and
cannot reserve space atomically across processes.

## Focused verification

The diagnostics, export and recording diagnostics tests exercise the writer
and message policies. The OCR, live window and pinned repository tests check
producer behavior independently. Run the optional
`snow-shot-diagnostics-performance-benchmark` with the Release performance
preset. It reports producer cost, time through flush and the number of records
written for repeated, changing and structured events.
