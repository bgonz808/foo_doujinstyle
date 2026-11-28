# Native dedicated census execution — r341 (#106)

One fresh release offer or archive-copy job per invocation. Existing native
catalog_offer_batch / catalog_archive_dispatch do actual HTTP, classification
and transactional commits. All offer forms, single worker; archive directory
only, no headers/artwork/full downloads. Reuses original cohort order and
current validated copy links. Unknown host records remain in catalog.

New native operation catalog_census_step, Windows only, explicit process
DOUJIN_CENSUS_APPROVED=1 plus policy_reviewed=true, migrated v2 catalog.
A dedicated private worker/operator must review site/provider policies and
configure external egress before enabling; no PR live workflow enabled.
Use --serve protocol, exact pinned worker, one local private catalog and one
writer. Request fields: operation, db, phase (offers or archives), ids (frozen
cohort <=1000), policy_reviewed, host_zlib for archive phase. Read-only
catalog_census_status reports aggregate ledger state. No URLs in step receipt.

Durable reservation commits before any network; 100 jobs per phase, 4096
application exchanges and 256 MiB combined application body bytes per pilot
catalog. Reserve 24 exchanges/4 MiB per step; release unused reservation only
on completed terminal result. Within step 18 exchanges/3 MiB per provider
family, one second between exchanges and minimum two seconds between steps;
90-second elapsed checks at exchange/read boundaries (not hard process
watchdog). HTTP 429/401/403/503 pauses indefinitely for operator review; no
retry before Retry-After by design. Interrupted/inflight and paused steps
block later dispatch; no automatic clearing or replay. Existing uncertain POST
ledger retained. Completed errors remain errors, not silently retried.
WinHTTP budget counts each explicit exchange before SendRequest, includes
redirects, outgoing POST body and bytes delivered by body reads; not headers,
TLS, OS retry/prefetch or wire traffic. Existing URL validation remains in
force; extra origin-family TLS:443 restriction in census scope only.

Portable native ledger/budget contract; live Windows transport enforcement
and persisted restart test still require qualification. No live run performed,
no persistent VM provisioned, no automatic release verdict. Do not run until
exact-head Windows CI, dedicated host egress/policy review, and migration audit.

Revision 342: bind exact ordered cohort to the private campaign, persist
provider-family reservation/actual counters (2048 exchanges/128 MiB each;
combined global cap unchanged), deny cross-family exchanges. Test persisted
inflight state across database close/reopen. Development-only operator CLI:

    python -m tools.catalog_census_run --worker <exe> --worker-sha256 <sha> --commit <sha> --manifest <private-manifest> --manifest-sha256 <sha> --catalog <working-v2-db> --phase offers --steps 10 --policy-reviewed --output <new-private-jsonl>

Archive phase adds --zlib and --zlib-sha256. CLI pins identities, invokes one
native step per process, fsyncs sanitized receipts and stops on errors/pause.
The native ledger is authoritative, not the CLI log. No live traffic in CI.
Do not execute before Windows integration and policy/egress qualification.

Revision 343 merges the qualified r340 migration audit into the census candidate; no new live traffic or production promotion.

Revision 344: r343 Windows builds/BinSkim and four other required workflows
passed; portable contract link omitted shared descriptor implementation
(parse_mega_link and validate_url). Reuse the already compiled descriptor and
utf8proc objects and existing dependency/coverage flags. Strict analysis
returned zero; portable gate failed before the new test executed. No change
to production behavior, no live requests.
