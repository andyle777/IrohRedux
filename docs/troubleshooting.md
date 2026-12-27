# Troubleshooting

Symptom → cause → action, for the failure modes this project has
actually documented. (Adapted from the compileiq-debug skill's
table discipline, NVIDIA-skills programme, 27 Dec 2026.)

| Symptom | Cause | Action |
|---|---|---|
| Browser build fails with a bare `Cannot read properties of undefined (reading 'magicString')` | `src/` gained ES2016+ syntax (`async`/`await`, `for...of`, `?.`, `??`) that buble cannot transpile | Find the new construct in `src/`, rewrite it as ES2015 (Promise chains, indexed loops), rebuild with `npm run dist` |
| `iroh serve` refuses to start | A token of at least 32 characters is required on every bind, loopback included (row 10, 27 Dec 2026); there is no tokenless mode | Pass `--token <32+ chars>` to `iroh serve`, and the same value to `iroh node --token` |
| Phone server reachable on the phone but not from the laptop | The app started serve without a non-loopback host/token, so it bound loopback only | Use the address **and token** shown on the app's status line |
| A leg reports unavailable on Windows though the tool is installed | Capability probing must resolve the bare name through `PATHEXT` | Fixed in `lib/capabilities.js` (27 Dec 2026); on older builds, add the tool's directory to `PATH` and restart |
| Scan schema validation rejects a real scan | Findings for `ONE_SIDED_BRANCH`, `ZERO_ITERATION_LOOP` and `THROWING_PATH` carry `neuron: null` by design | Fixed in `schemas/scan.schema.json` (27 Dec 2026): `neuron` accepts object or null |
| Python client raises `subprocess.TimeoutExpired` | The CLI ran past the 60 s client timeout | Fixed in `python/iroh/__init__.py` (27 Dec 2026): the timeout surfaces as `TraceError` |
| C++ client leaves `iroh-*` files in the temp directory | `Client::run()` returned before removing its temp file | Fixed in `cpp/iroh.hpp` (27 Dec 2026) |
| Suite summary understates the C++ leg | `tests/suite-summary.js` group count predates the current 13 test binaries | Known gap, recorded in the 27 Dec 2026 audit; the leg's pass/fail still comes from `make`'s exit code |
| A scan diff says `complete: false` with no truncation counts | One scan does not record `summary.findingsTruncated` | Absent is unknown, not zero (27 Dec 2026): re-scan with a current build so the field is present |
