# STAGED SPEC — IrohRedux fix-suggestion surface (Smart Paste ADAPT)

Source: GOOGLE-SMART-PASTE-2026.md — the model is tuned for
precision over recall (65% exact-match precision operating point,
confidence-gated) and auto-apply was rejected on an explicit trust
argument: unnoticed unwanted changes erode trust in all AI features.

Cell verdict (matrix chunk 4): IrohRedux is a scanner, not an
editor; no paste feature transfers and **no change to current
scan/analyse behaviour is proposed**. This spec therefore governs
only a hypothetical future fix-suggestion surface:

1. Precision-gated: a suggestion is shown only above a stated
   confidence/precision threshold; below it, the finding stands
   alone with no suggested fix.
2. Diff always: every suggestion is presented as a diff preview.
3. Never auto-apply: acceptance is an explicit act by the user per
   suggestion; there is no bulk or silent apply path.
4. Trust accounting: a wrong applied suggestion is charged against
   the scanner's whole trust budget — suggestion quality is
   reported with the same unit/denominator/window discipline as
   scan findings.

Test plan (if the surface is ever built): (a) a seeded wrong fix
below threshold is never shown; (b) a shown suggestion renders as a
diff and leaves the file byte-identical until acceptance;
(c) acceptance applies exactly the shown diff and nothing else.

Relation to Google-150 B3: distinct from B3's held ADAPT candidate
(`check_database()` naming per-path differences), which remains
held and is not re-proposed here. This branch made no code change
and ran no IrohRedux suite; the recorded baseline stands at
1,036/0 (fresh clone at `f9f4e506`, 29 Dec proof run).
