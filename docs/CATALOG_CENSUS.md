# Incremental catalog census (#106, #135)

Revision 337: closed-backup-only, private offline census planner; no live network
or production runtime changes. Freeze seed/population once, reuse the manifest
against subsequent backups without substituting failed IDs. The legacy seed
algorithm matches the existing 2026-11-26 manifest.

    python -m tools.catalog_census --db seed.sqlite --freeze-seed foo_doujinstyle-census-v1-2026-11-26 --output private-manifest.json
    python -m tools.catalog_census --db backup.sqlite --manifest private-manifest.json --size 100 --batch 10 --output private-report.json
    python -m tools.catalog_census --db next-backup.sqlite --manifest private-manifest.json --size 1000 --batch 10 --output private-next.json

Outputs contain private release/copy IDs and host-family names; never publish raw
DB, manifest or report. Publish reviewed aggregates only. Current vs historical
associations distinct; deduplicate multiple sources pointing to one copy. Count
host x archive x method x audio suffix x encryption with separate evidence grades,
do not infer codec or playback. Rank observed gaps by affected distinct releases
and copies, including other known structural candidates and unresolved alternatives.
These are overlapping impact indicators, not additive or causal gains.

Next batch only never-checked offer IDs and never-checked eligible known-provider
copies; no automatic error retries. Existing native catalog_offer_batch and
catalog_archive_dispatch are the intended execution paths (workers=1, header/cover
false initially), NOT new Python runtime or direct scraper. Validate current
native catalog_index_plan and provider policy before dispatch, preserve SQLite
commit and uncertain POST markers. Existing native schema rejects newer versions;
actual legacy migration on disposable backup, logical row preservation and
idempotent reopen still required. Native archive dispatch currently hardcodes
2 MiB and 12 requests per copy; enforce cumulative and per-origin budgets and
429 pause before enabling a persistent live lane. Use private durable local
volume, one writer, backup/restore and disposable candidate build snapshots.
Hosted ephemeral CI is not a deployed long-lived VM. No live acquisition yet.

Revision 338 reconciles r337 with merged playback matrix r336; both test suites retained.

## Execution
Use production catalog_index_dispatch and its returned archive plan with
catalog_archive_dispatch; directory-only idle planning already avoids
re-inspecting completed directories. No separate census scheduler. r348
retains offline cohort/cardinality reporting and native migration audit;
removes the redundant r344 dedicated execution path. The portable 1,000-release
fixture exercises real native planning/commits/reopen/dedup and unsupported
host retention, with synthetic transport responses only.
Live hosted runs r345–347 paused before offers; r347 verified report
[15288413756](https://github.com/bgonz808/foo_doujinstyle/actions/runs/46207969646/artifacts/15288413756)
reports 25/25 paths disallowed and 10s maximum delay. Live census disabled
pending verified site permission; no retries or alternate access route.

## Hosted cumulative pilot
r350: frozen first 100 public release IDs. Carry r349 metadata-only observations (15 attempted, 14 successful, 15 copies; source artifact 15290066295), skip all previously attempted IDs including unresolved POST 2472. Process remaining 85 sequentially with at least 10 seconds between jobs; interleave production directory-only archive probes and dedup per copy. Stop on actual HTTP policy/rate-limit errors; quarantine an individual completed non-policy form failure without replay. Normalize Bandcamp subdomains in aggregate; preview vs free archive tracked #142. Prior raw URLs were not retained, so earlier copies remain uninspected until a separately approved re-resolution or private catalog recovery. Cumulative metadata projection only, not a reconstructed native DB.

## 1,000-release continuation
r351: verify exact prior report SHA-256, skip all 100 attempted IDs, extend the immutable original cohort to 1,000. Single worker, same cadence, 300-minute soft budget; partial results are valid. Log sanitized cumulative readings every 10 releases or 60 seconds at commit boundaries; raw URLs and native diagnostics remain private. Cross-run metadata receipt only. Prior unknown copies still require authorized re-resolution or private catalog recovery. No automatic replay on failure.

r352: resume at 101/1000 from verified r351 receipt. r351 passed 900 IDs to a native archive filter capped at 512; scope archive dispatch to the current release. Preserve per-form POST status, redirect shape and stage in the existing listing observation; report URL subtype, archive failure stage/status, signature class and available probe counters, without URLs/keys/raw messages. Historical missing details explicitly labeled; no replay.

r353: verified r352 partial report, resume after 166. Stop archive requests to MediaFire after its 403; continue distinct DoujinStyle offers and independent MEGA probes. Persist provider pauses and deferred copy reasons; do not replay prior copy identities. Site access denial or uncertain site POST still pauses site acquisition. Additive diagnostics parity validated independently of legacy fields; fix MEGA quota classification.

## r356 — offline qualification only
r353's 834 unexplained acquisitions are invalid as catalog negatives; retain the r352 checkpoint and the failed run receipt. Native offer and archive events carry bounded method/status/stage/WinHTTP hop evidence; runner exports only allowlisted fields and a one-way error fingerprint. Distinguish observed-negative, unresolved, partial and acquisition-failed outcomes. Latching circuit opens on 3 consecutive acquisition failures or 5 of the last 10, no automatic reset. Site denial remains immediate; provider denial remains scoped. No live workflow gate enabled for this revision. Prior 834 root cause cannot be recovered from sanitized receipt.

## Explicit checkpointed restart
Use **Windows x64 ETW test component (unqualified)** → Run workflow → main. Enable census_resume only, leave live_provider_smoke false. Default initial pilot: 20 new releases, prior run 46220612602 and pinned report digest. After reviewing the resulting metadata-only report, use its run ID and report.json SHA-256 with a new explicit dispatch. Clean partial receipts preserve the frozen prefix, prior provider pauses, quarantines and copy deduplication; interrupted, circuit-open or acquisition-failure receipts require separate review, not automatic replay. Maximum 834 new releases per dispatch, subject to existing cadence, deadline and immediate policy stops. Do not dispatch concurrent or stale checkpoint runs. No normal PR/push enables census. The manual event, owner, main ref, first attempt, and explicit step authorization must all agree. Prior MediaFire pause remains in force.

## r361 — r359 dispatch refused before any census request
Run [46319886949](https://github.com/bgonz808/foo_doujinstyle/actions/runs/46319886949) (main 808896f, attempt 1, max 834) rendered the number input as `834.0`; argparse `int` rejected it, the census step exited in 0.8 s and wrote no report. No robots, offer or archive request was issued, so the r352 checkpoint (166 attempted, 150 resolved, 153 copies, MediaFire paused) is unchanged and remains the resume point; its artifact expires 2027-02-27. `--max-new` now accepts only integral decimals (`834`, `834.0`). Argument refusals and unexpected exceptions print a fixed public `CENSUS-PREFLIGHT` reason; tracebacks stay in the private log. An offline stub-transport harness now drives `execute()` end to end over the real schema: clean continuation and chained resume without replay, provider-pause and prior-copy deferral, 3-consecutive and full-window 5/10 breakers, and immediate site denial. The stub does not qualify native HTTP or catalog behavior. The 5/10 rule evaluates only once 10 outcomes exist, so up to 6 non-consecutive acquisition failures can occur in the first 9 releases of a dispatch.
