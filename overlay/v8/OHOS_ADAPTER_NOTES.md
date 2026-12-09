# OHOS V8 patches (Chromium 158)

On `hmos-158-adapter` (V8 revision `87d7094b57ea42ac78cc43b88db46808eca9829f`,
pinned by Chromium `158.0.8127.107`), `patches/migration-158/v8.patch` and
`patches/ohos-runtime-v8-subrepo-158.patch` are the single source of truth for
V8 source changes. Duplicate whole-file copies in `overlay/v8/` were removed so
overlay sync cannot overwrite future V8 security/minor updates.

On OHOS, an emulated address subspace can map shared buffers within its owned
reservation. Private/shared allocations use the same region allocator, and
freeing a shared mapping restores the PROT_NONE reservation before reuse.
This avoids failed random shared-mapping hints beyond the phone's usable
address space without disabling the V8 sandbox or returning external memory.
Other platforms retain upstream behavior.

The corresponding V8 unit test occupies the unreserved half, then checks shared
aliases, offsets, repeated private/shared reuse and preservation of reservations.
It was added for the V8 test target; it has not been run locally.

Use the existing source-overlay delivery and push-triggered native build.
Do not edit CI workflows, CI scripts, or build orchestration for this change.
