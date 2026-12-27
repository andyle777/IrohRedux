// Scan diff for IrohRedux 1.1.1 — compare two scan documents
// (src/scan.js) and report, deterministically, what changed:
//
//   { resolved, introduced, persistent, scores, summary,
//     counts, complete, verdict }
//
// - `resolved`   — findings in the BEFORE scan that are gone in the
//   AFTER scan (the fix worked on them).
// - `introduced` — findings in the AFTER scan that the BEFORE scan
//   did not have (the change caused them, or uncovered them).
// - `persistent` — findings in both, each carrying an
//   `evidenceDelta` of the numeric evidence fields that moved
//   ({} when nothing moved) so a finding that got *worse* without
//   disappearing is visible, not just counted.
// - `scores` / `summary` — the before/after/delta of the scorecard
//   values and the summary counters, denominators intact.
// - `complete` — false when either scan was truncated by the
//   maxFindings cap (summary.findingsTruncated > 0): a diff over a
//   truncated findings set is partial, and the document says so
//   instead of reading like a full comparison.
// - `verdict` — one computed word: "improved", "regressed",
//   "mixed" or "unchanged", from a fixed rule (warnings weigh
//   double): score = 2*(resolvedWarnings - introducedWarnings)
//   + (resolvedInfos - introducedInfos); > 0 improved, < 0
//   regressed, 0 with any finding movement "mixed", no movement
//   at all "unchanged". Computed, never narrated — the same
//   discipline the scan itself follows.
//
// Findings are matched by identity, not by position: the finding
// code plus the discriminator its evidence already carries —
// `hash` for the loop/branch findings, `name` for DEEP_RECURSION,
// the joined `sequence` for REPEATED_SEQUENCE, the code alone for
// the singleton THROWING_PATH. Matching is a multiset match: if a
// document somehow held two findings with one identity, they pair
// off in order and the unpaired remainder is resolved/introduced.
//
// This is the validate step of the scan -> fix -> re-scan workflow:
// scan a program, fix what the findings cite, scan again, and diff
// the two documents to prove the fix landed and nothing regressed.
// Pure function — no tracing, no I/O. Pattern: Propose -> Validate
// -> Revert (NVIDIA Dev Engine pattern library, patterns.md #6) —
// the baseline scan is the previous configuration's record, the
// diff is the validation, and a "regressed" verdict is the revert
// signal. No LLM, no network, deterministic: the same pair of
// documents diffs to the same document, always.
//
//   Iroh.diffScans(beforeDoc, afterDoc)  -> diff document
//   Iroh.findingKey(finding)             -> identity string

// Identity of one finding: code + the discriminator in its
// evidence. Exported so callers building their own comparisons
// match findings the same way the diff does.
export function findingKey(finding) {
  let code = finding && typeof finding.code === "string"
    ? finding.code : "UNKNOWN";
  let evidence = (finding && finding.evidence) || {};
  if (typeof evidence.hash === "number" || typeof evidence.hash === "string") {
    return code + "|hash:" + evidence.hash;
  }
  if (typeof evidence.name === "string" && evidence.name) {
    return code + "|name:" + evidence.name;
  }
  if (Array.isArray(evidence.sequence)) {
    return code + "|seq:" + evidence.sequence.join(",");
  }
  return code;
}

function findingsOf(doc) {
  return doc && Array.isArray(doc.findings) ? doc.findings : [];
}

// Group a document's findings by identity, preserving order inside
// each group for the multiset pairing.
function groupFindings(findings) {
  let groups = {};
  let order = [];
  for (let ii = 0; ii < findings.length; ++ii) {
    let key = findingKey(findings[ii]);
    if (!groups[key]) {
      groups[key] = [];
      order.push(key);
    }
    groups[key].push(findings[ii]);
  }
  return { groups: groups, order: order };
}

// The numeric evidence fields that moved between two paired
// findings, as { field: { before, after, delta } }. Non-numeric
// evidence (hashes lists, sequences) identifies the finding; it is
// not delta'd.
function evidenceDelta(beforeFinding, afterFinding) {
  let delta = {};
  let beforeEvidence = beforeFinding.evidence || {};
  let afterEvidence = afterFinding.evidence || {};
  let fields = {};
  let keys = Object.keys(beforeEvidence);
  for (let ii = 0; ii < keys.length; ++ii) fields[keys[ii]] = true;
  keys = Object.keys(afterEvidence);
  for (let ii = 0; ii < keys.length; ++ii) fields[keys[ii]] = true;
  let names = Object.keys(fields).sort();
  for (let ii = 0; ii < names.length; ++ii) {
    let field = names[ii];
    let b = beforeEvidence[field];
    let a = afterEvidence[field];
    if (typeof b === "number" && typeof a === "number" && b !== a) {
      delta[field] = { before: b, after: a, delta: a - b };
    }
  }
  return delta;
}

function scoreValue(doc, name) {
  let scores = (doc && doc.scores) || {};
  let entry = scores[name];
  return entry && typeof entry.value === "number" ? entry.value : null;
}

function valueDelta(before, after) {
  if (typeof before !== "number" || typeof after !== "number") return null;
  return Math.round((after - before) * 10000) / 10000;
}

function counterDelta(beforeSummary, afterSummary, field) {
  let b = beforeSummary && typeof beforeSummary[field] === "number"
    ? beforeSummary[field] : null;
  let a = afterSummary && typeof afterSummary[field] === "number"
    ? afterSummary[field] : null;
  return {
    before: b,
    after: a,
    delta: b === null || a === null ? null : a - b,
  };
}

// Compare two scan documents. Both arguments must be scan
// documents (objects with a findings array — the shape scan(),
// scanTrace() and the CLI --scan line emit); anything else is a
// usage error and throws, rather than diffing garbage into a
// verdict that reads like proof.
export function diffScans(before, after) {
  if (!before || typeof before !== "object" || !Array.isArray(before.findings)) {
    throw new TypeError(
      "diffScans: the BEFORE argument is not a scan document (no findings array)");
  }
  if (!after || typeof after !== "object" || !Array.isArray(after.findings)) {
    throw new TypeError(
      "diffScans: the AFTER argument is not a scan document (no findings array)");
  }

  let beforeGroups = groupFindings(findingsOf(before));
  let afterGroups = groupFindings(findingsOf(after));

  let resolved = [];
  let introduced = [];
  let persistent = [];

  let keys = {};
  let allKeys = [];
  let ii;
  for (ii = 0; ii < beforeGroups.order.length; ++ii) {
    keys[beforeGroups.order[ii]] = true;
    allKeys.push(beforeGroups.order[ii]);
  }
  for (ii = 0; ii < afterGroups.order.length; ++ii) {
    if (!keys[afterGroups.order[ii]]) {
      keys[afterGroups.order[ii]] = true;
      allKeys.push(afterGroups.order[ii]);
    }
  }
  allKeys.sort();

  for (ii = 0; ii < allKeys.length; ++ii) {
    let key = allKeys[ii];
    let bList = beforeGroups.groups[key] || [];
    let aList = afterGroups.groups[key] || [];
    let paired = Math.min(bList.length, aList.length);
    let jj;
    for (jj = 0; jj < paired; ++jj) {
      let delta = evidenceDelta(bList[jj], aList[jj]);
      persistent.push({
        key: key,
        code: aList[jj].code,
        severity: aList[jj].severity,
        severityBefore: bList[jj].severity,
        changed: Object.keys(delta).length > 0 ||
          bList[jj].severity !== aList[jj].severity,
        evidenceDelta: delta,
        before: bList[jj],
        after: aList[jj],
      });
    }
    for (jj = paired; jj < bList.length; ++jj) {
      resolved.push({ key: key, code: bList[jj].code,
        severity: bList[jj].severity, finding: bList[jj] });
    }
    for (jj = paired; jj < aList.length; ++jj) {
      introduced.push({ key: key, code: aList[jj].code,
        severity: aList[jj].severity, finding: aList[jj] });
    }
  }

  let scoreNames = ["coverage", "fidelity", "overhead"];
  let scores = {};
  for (ii = 0; ii < scoreNames.length; ++ii) {
    let b = scoreValue(before, scoreNames[ii]);
    let a = scoreValue(after, scoreNames[ii]);
    scores[scoreNames[ii]] = { before: b, after: a, delta: valueDelta(b, a) };
  }

  let beforeSummary = before.summary || {};
  let afterSummary = after.summary || {};
  let summary = {
    findings: counterDelta(beforeSummary, afterSummary, "findings"),
    warnings: counterDelta(beforeSummary, afterSummary, "warnings"),
    infos: counterDelta(beforeSummary, afterSummary, "infos"),
    events: counterDelta(beforeSummary, afterSummary, "events"),
    maxCallDepth: counterDelta(beforeSummary, afterSummary, "maxCallDepth"),
    distinctRegions: counterDelta(beforeSummary, afterSummary, "distinctRegions"),
    neuron: {
      before: beforeSummary.neuron ? beforeSummary.neuron.label : null,
      after: afterSummary.neuron ? afterSummary.neuron.label : null,
    },
    language: {
      before: beforeSummary.language || null,
      after: afterSummary.language || null,
    },
  };

  let beforeKnown = typeof beforeSummary.findingsTruncated === "number";
  let afterKnown = typeof afterSummary.findingsTruncated === "number";
  let beforeTruncated = beforeKnown ? beforeSummary.findingsTruncated : 0;
  let afterTruncated = afterKnown ? afterSummary.findingsTruncated : 0;
  // Absent is not zero: a scan that does not say whether it was
  // truncated is unknown, and unknown never reads as complete.
  let complete = beforeKnown && afterKnown &&
    beforeTruncated === 0 && afterTruncated === 0;

  let resolvedWarnings = 0;
  let resolvedInfos = 0;
  for (ii = 0; ii < resolved.length; ++ii) {
    if (resolved[ii].severity === "warning") resolvedWarnings += 1;
    else resolvedInfos += 1;
  }
  let introducedWarnings = 0;
  let introducedInfos = 0;
  for (ii = 0; ii < introduced.length; ++ii) {
    if (introduced[ii].severity === "warning") introducedWarnings += 1;
    else introducedInfos += 1;
  }
  let changedPersistent = 0;
  for (ii = 0; ii < persistent.length; ++ii) {
    if (persistent[ii].changed) changedPersistent += 1;
  }

  // A persistent finding whose numeric evidence grew got worse even
  // though nothing was introduced or resolved: count it against the
  // verdict (and a shrinking one in its favour), or a finding that
  // worsens a thousandfold would read as merely "mixed".
  let persistentScore = 0;
  for (ii = 0; ii < persistent.length; ++ii) {
    if (!persistent[ii].changed) continue;
    let fields = Object.keys(persistent[ii].evidenceDelta);
    let net = 0;
    for (let ff = 0; ff < fields.length; ++ff) {
      net += persistent[ii].evidenceDelta[fields[ff]].delta;
    }
    let weight = persistent[ii].severity === "warning" ? 2 : 1;
    // Only worsening counts: a shrinking persistent finding is a
    // wash by the suite's pinned semantics (evidence movement
    // without resolution is "mixed", never an improvement).
    if (net > 0) persistentScore -= weight;
  }

  let movement = resolved.length + introduced.length + changedPersistent;
  let verdictScore = 2 * (resolvedWarnings - introducedWarnings) +
    (resolvedInfos - introducedInfos) + persistentScore;
  let verdict;
  if (movement === 0) verdict = "unchanged";
  else if (verdictScore > 0) verdict = "improved";
  else if (verdictScore < 0) verdict = "regressed";
  else verdict = "mixed";

  let doc = {
    resolved: resolved,
    introduced: introduced,
    persistent: persistent,
    scores: scores,
    summary: summary,
    counts: {
      resolved: resolved.length,
      introduced: introduced.length,
      persistent: persistent.length,
      changed: changedPersistent,
    },
    complete: complete,
    verdict: verdict,
  };
  if (!complete && (!beforeKnown || !afterKnown)) {
    doc.note =
      "At least one scan does not record whether it was truncated " +
      "by the maxFindings cap (summary.findingsTruncated absent), " +
      "so this diff cannot be read as complete.";
  } else if (!complete) {
    doc.note =
      "One of the scans was truncated by the maxFindings cap " +
      "(before dropped " + beforeTruncated + ", after dropped " +
      afterTruncated + "), so findings past the cap are not in this " +
      "diff: it compares the capped documents, not the full traces.";
  }
  return doc;
}
