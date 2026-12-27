# Dev Engine runbook

How changes to IrohRedux are reviewed, verified and landed. This
runbook adopts three workflows from the NVIDIA skills library
reviewed in the 27 Dec 2026 NVIDIA-skills upgrade programme
(register: `SKILL-REGISTER.md` in the programme workspace):

- **code-review (ADOPT)** — every change is reviewed on two axes
  before it lands: *Standards* (does the code follow this repo's
  conventions — deterministic output, no new dependencies for the
  JS engine, ES2015-only syntax in `src/` so the buble browser
  build keeps working) and *Spec* (does it do what the change
  claims, with a test that failed before and passes after).
  A change that passes only one axis does not land.
- **iroh-self-check (ADOPT)** — no claim about the engine is made
  from intention. Run the code through the engine itself and quote
  the actual output: the suite summary line, the scan document,
  and for scan-diff the *computed* verdict word from `diffScans`,
  never a paraphrase of it.
- **mcore-create-issue (ADOPT, retargeted)** — when CI fails on
  `andyle777/IrohRedux`, file a structured GitHub issue on that
  repo carrying: the failed workflow/job, the extracted root
  cause (the first failing assertion or error, quoted), and a
  link to the run log. One issue per distinct root cause; close
  it from the fixing commit.

## Landing checklist

1. Scan every changed JS file: `node cli/iroh.js <file> --scan`
   and hand-verify each finding (genuine / benign / artifact).
2. Two-axis review (above) on the full diff.
3. Full suite: `npm test` — quote the summary line against the
   previous baseline; a red leg is named, never averaged away.
4. Gates: `npm run check:dist`, `npm run test:types`,
   `npm run check:api-txt`, `npm run check:catalog`.
5. Serve contract check: `iroh serve` still prints exactly one
   parseable `{"type":"listening",...}` line on stdout.
6. Push, then verify every pushed file's blob SHA against the
   local file's `git hash-object`.
